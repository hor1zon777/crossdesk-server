#include <algorithm>
#include <memory>

#include "account_policy.h"
#include "controller_identity.h"
#include "log.h"
#include "signal_negotiation.h"

namespace {
constexpr size_t kMaxDeviceName = 64, kMaxClientLabel = 32;

// 仅用于展示的文本：去掉控制字符并按字节上限截断（不截断 UTF-8 多字节序列中间）。
std::string SanitizeText(const json& request, const char* field, size_t limit) {
  const auto it = request.find(field);
  if (it == request.end() || !it->is_string()) return {};
  std::string result;
  for (const unsigned char c : it->get_ref<const std::string&>()) {
    if (c < 0x20 || c == 0x7f) continue;
    result += static_cast<char>(c);
  }
  if (result.size() > limit) {
    size_t end = limit;
    while (end > 0 && (static_cast<unsigned char>(result[end]) & 0xc0) == 0x80) --end;
    result.resize(end);
  }
  return result;
}

std::string TokenField(const json& request) {
  const auto it = request.find("account_token");
  return it != request.end() && it->is_string() ? it->get<std::string>() : std::string();
}
}  // namespace

std::string SignalNegotiation::AccountDeviceId(websocketpp::connection_hdl hdl) const {
  // 设备密钥是可选项：密钥验证的设备优先，其次是通过密码/重连令牌认证的持久设备。
  // 未验证的 C-xxx、Web/CLI 临时身份不代表任何可被控制的设备。
  const auto verified = transmission_manager_->GetVerifiedDeviceId(hdl);
  if (!verified.empty()) return verified;
  const auto id = transmission_manager_->GetUserId(hdl);
  if (id.empty() || id.rfind("C-", 0) == 0 || IsTemporaryControllerId(id) ||
      IsTemporaryControllerRegistration(id))
    return {};
  return id;
}

std::optional<DeviceAccount> SignalNegotiation::ResolveAccount(
    websocketpp::connection_hdl hdl, const json& request, bool* invalid_token) {
  if (invalid_token) *invalid_token = false;
  const auto token = TokenField(request);
  if (!token.empty()) {
    auto account = device_db_manager_->VerifyAccountSession(token);
    if (!account && invalid_token) *invalid_token = true;
    return account;
  }
  const auto device = AccountDeviceId(hdl);
  return device.empty() ? std::nullopt : device_db_manager_->ReadDeviceAccount(device);
}

bool SignalNegotiation::account_request(websocketpp::connection_hdl hdl,
                                        const json& j,
                                        const std::string& source_address,
                                        const CredentialDispatch& dispatch) {
  const auto type = j.at("type").get<std::string>();
  json reply{{"type", type}, {"status", "failed"}};
  const auto request_id = j.find("request_id");
  if (request_id != j.end()) {
    if (!request_id->is_string() || request_id->get_ref<const std::string&>().size() > 64)
      return false;
    reply["request_id"] = *request_id;
  }
  auto fail = [&](const char* code) {
    reply["error_code"] = code;
    send_msg_(hdl, reply);
    return true;
  };

  // 任何已登录的信令连接都可以使用账号（含移动端、Web、CLI 临时身份）。
  const auto identity = transmission_manager_->GetUserId(hdl);
  if (hdl.expired() || identity.empty()) return fail("NOT_AUTHENTICATED");
  const auto device_id = AccountDeviceId(hdl);
  const auto token = TokenField(j);

  if (type == "account_logout") {
    if (!token.empty()) device_db_manager_->RevokeAccountSession(token);
    // 默认同时解除本设备的绑定；移动端等未绑定设备的客户端不受影响。
    const auto unbind = j.find("unbind_device");
    if (!device_id.empty() && (unbind == j.end() || !unbind->is_boolean() || unbind->get<bool>())) {
      if (device_db_manager_->ReadDeviceAccount(device_id)) {
        if (!device_db_manager_->UnbindAccountDevice(device_id)) return fail("SERVER_ERROR");
        device_db_manager_->RevokeDeviceAccountSessions(device_id);
        LOG_INFO("Device [{}] signed out of its account", device_id);
      }
    }
    reply["status"] = "success";
    send_msg_(hdl, reply);
    return true;
  }

  if (type == "account_devices") {
    bool invalid = false;
    const auto account = ResolveAccount(hdl, j, &invalid);
    if (invalid) return fail("ACCOUNT_SESSION_INVALID");
    reply["status"] = "success";
    reply["devices"] = json::array();
    reply["logged_in"] = account.has_value();
    if (account) {
      reply["username"] = account->username;
      const auto bound = device_id.empty() ? std::nullopt
                                           : device_db_manager_->ReadDeviceAccount(device_id);
      reply["device_bound"] = bound && bound->account_id == account->account_id;
      const auto name = SanitizeText(j, "device_name", kMaxDeviceName);
      if (reply["device_bound"] == true && !name.empty())
        device_db_manager_->UpdateAccountDeviceName(device_id, name);
      for (const auto& device : device_db_manager_->ListAccountDevices(account->account_id)) {
        reply["devices"].push_back({{"id", device.device_id},
                                    {"name", device.device_name},
                                    {"platform", device.client_platform},
                                    {"version", device.client_version},
                                    {"online", device.online},
                                    {"self", device.device_id == device_id}});
      }
    }
    send_msg_(hdl, reply);
    return true;
  }

  if (type == "account_remove_device") {
    bool invalid = false;
    const auto account = ResolveAccount(hdl, j, &invalid);
    if (invalid) return fail("ACCOUNT_SESSION_INVALID");
    if (!account) return fail("NOT_SIGNED_IN");
    const auto target = j.find("device_id");
    if (target == j.end() || !target->is_string()) return fail("DEVICE_NOT_FOUND");
    const auto target_id = target->get<std::string>();
    const auto bound = device_db_manager_->ReadDeviceAccount(target_id);
    if (!bound || bound->account_id != account->account_id) return fail("DEVICE_NOT_FOUND");
    if (!device_db_manager_->UnbindAccountDevice(target_id)) return fail("SERVER_ERROR");
    device_db_manager_->RevokeDeviceAccountSessions(target_id);
    LOG_INFO("Account [{}] removed device [{}]", account->username, target_id);
    reply["status"] = "success";
    reply["device_id"] = target_id;
    send_msg_(hdl, reply);
    return true;
  }

  // 以下请求都需要计算 Argon2id，失败预算的来源与设备密码校验一致。
  const auto controller = transmission_manager_->GetVerifiedDeviceId(hdl);
  const auto principal = json::array({controller.empty() ? "ip" : "controller",
      controller.empty() ? (source_address.empty() ? "unknown" : source_address) : controller});
  const auto source_key = principal.dump();
  auto pair_key_for = [&](const std::string& username) {
    auto pair = principal;
    pair.push_back("account:" + username);
    return pair.dump();
  };
  auto throttled = [&](const std::string& pair_key) {
    const auto manual = device_db_manager_->PasswordRiskDelay(source_address, controller);
    const int retry_after = std::max(manual.value_or(1),
        device_auth_limiter_->CooldownRemaining(source_key, pair_key));
    if (manual && retry_after == 0) return false;
    reply["retry_after"] = retry_after;
    fail(manual ? "AUTHENTICATION_THROTTLED" : "CREDENTIAL_SERVICE_BUSY");
    return true;
  };

  if (type == "account_change_password") {
    bool invalid = false;
    const auto account = ResolveAccount(hdl, j, &invalid);
    if (invalid) return fail("ACCOUNT_SESSION_INVALID");
    if (!account) return fail("NOT_SIGNED_IN");
    if (!j.contains("old_password") || !j["old_password"].is_string() ||
        !j.contains("new_password") || !j["new_password"].is_string())
      return fail("AUTHENTICATION_FAILED");
    const auto old_password = j["old_password"].get<std::string>();
    const auto new_password = j["new_password"].get<std::string>();
    if (!account_policy::ValidPassword(new_password)) return fail("INVALID_PASSWORD");
    const auto pair_key = pair_key_for(account->username);
    if (throttled(pair_key)) return true;
    const auto record = device_db_manager_->ReadAccount(account->username);
    if (!record) return fail("SERVER_ERROR");
    RunCredentialWork(hdl, source_address, reply,
        [this, hdl, identity, source_address, controller, old_password, new_password,
         record, source_key, pair_key, token, reply]() mutable -> std::function<void()> {
          const auto result = device_auth_limiter_->Verify(source_key, pair_key, [&] {
                return DevicePassword::Verify(record->password, old_password).has_value();
              }, DeviceAuthLimiter::Operation::AccountLogin);
          const auto replacement = result.authenticated
              ? DevicePassword::Hash(new_password) : std::nullopt;
          return [this, hdl, identity, source_address, controller, record, result,
                  replacement, token, reply]() mutable {
            if (hdl.expired() || transmission_manager_->GetUserId(hdl) != identity) return;
            const auto current = device_db_manager_->PasswordRiskDelay(source_address, controller);
            if (!current || *current > 0) {
              reply["error_code"] = current ? "AUTHENTICATION_THROTTLED" : "CREDENTIAL_SERVICE_BUSY";
              reply["retry_after"] = current.value_or(1);
            } else if (!result.authenticated) {
              reply["error_code"] = result.retry_after > 0 ? "AUTHENTICATION_THROTTLED"
                                                           : "AUTHENTICATION_FAILED";
              if (result.retry_after > 0) reply["retry_after"] = result.retry_after;
            } else if (!replacement || !device_db_manager_->UpdateAccountPassword(
                           record->account_id, record->password, *replacement)) {
              reply["error_code"] = "SERVER_ERROR";
            } else {
              // 修改密码后其他会话全部失效，只保留发起修改的会话。
              device_db_manager_->RevokeAccountSessions(record->account_id, token);
              LOG_INFO("Account [{}] changed its password", record->username);
              reply["status"] = "success";
            }
            send_msg_(hdl, reply);
          };
        },
        dispatch);
    return true;
  }

  if (type != "account_login" && type != "account_register") return false;
  const bool registration = type == "account_register";
  std::string username;
  if (!j.contains("username") || !j["username"].is_string() ||
      !account_policy::NormalizeUsername(j["username"].get<std::string>(), username))
    return fail("INVALID_USERNAME");
  if (!j.contains("password") || !j["password"].is_string() ||
      !account_policy::ValidPassword(j["password"].get_ref<const std::string&>()))
    return fail(registration ? "INVALID_PASSWORD" : "AUTHENTICATION_FAILED");
  if (registration && !account_registration_) return fail("REGISTRATION_DISABLED");
  const auto password = j["password"].get<std::string>();
  const auto device_name = SanitizeText(j, "device_name", kMaxDeviceName);
  const auto client = SanitizeText(j, "client", kMaxClientLabel);
  // 兼容首版桌面端：未指定时持久设备默认绑定；移动端/Web/CLI 应发送 false。
  const auto bind_field = j.find("bind_device");
  const bool bind = !device_id.empty() &&
      (bind_field == j.end() || !bind_field->is_boolean() || bind_field->get<bool>());
  reply["username"] = username;

  // 登录或注册成功后的公共收尾：按需绑定设备并签发会话令牌。
  auto complete = [this, hdl, identity, device_id, device_name, client, bind](
                      json reply, int64_t account_id, const std::string& name) {
    if (hdl.expired() || transmission_manager_->GetUserId(hdl) != identity) return;
    if (bind && !device_db_manager_->BindAccountDevice(account_id, device_id, device_name)) {
      reply["error_code"] = device_db_manager_->ListAccountDevices(account_id).size() >=
              DeviceDBManager::kMaxAccountDevices ? "DEVICE_LIMIT" : "SERVER_ERROR";
      send_msg_(hdl, reply);
      return;
    }
    const auto session = device_db_manager_->IssueAccountSession(
        account_id, bind ? device_id : "", client);
    if (!session) {
      reply["error_code"] = "SERVER_ERROR";
      send_msg_(hdl, reply);
      return;
    }
    reply["status"] = "success";
    reply["username"] = name;
    reply["account_token"] = session->token;
    reply["token_expires_at"] = session->expires_at;
    reply["device_bound"] = bind;
    send_msg_(hdl, reply);
  };

  if (registration) {
    // 注册只做一次 Argon2id 哈希，仍受每个来源的凭据计算配额约束。
    RunCredentialWork(hdl, source_address, reply,
        [this, hdl, identity, username, password, reply, complete]() mutable -> std::function<void()> {
          const auto record = DevicePassword::Hash(password);
          return [this, hdl, identity, username, record, reply, complete]() mutable {
            if (hdl.expired() || transmission_manager_->GetUserId(hdl) != identity) return;
            int64_t account_id = 0;
            const auto created = record
                ? device_db_manager_->CreateAccount(username, *record, &account_id)
                : AccountCreateResult::Failed;
            if (created != AccountCreateResult::Created) {
              reply["error_code"] = created == AccountCreateResult::Exists ? "ACCOUNT_EXISTS"
                                                                          : "SERVER_ERROR";
              send_msg_(hdl, reply);
              return;
            }
            LOG_INFO("Account [{}] registered by [{}]", username, identity);
            complete(reply, account_id, username);
          };
        },
        dispatch);
    return true;
  }

  const auto pair_key = pair_key_for(username);
  if (throttled(pair_key)) return true;
  const auto record = device_db_manager_->ReadAccount(username);
  RunCredentialWork(hdl, source_address, reply,
      [this, hdl, identity, source_address, controller, password, record, source_key,
       pair_key, reply, complete]() mutable -> std::function<void()> {
        // 账号不存在时也执行一次等价的 Argon2id 计算，避免泄露用户名是否存在。
        std::optional<DevicePasswordRecord> stored;
        if (record) stored = record->password;
        const auto result = device_auth_limiter_->Verify(source_key, pair_key, [&] {
              return DevicePassword::Verify(stored, password).has_value() && record.has_value();
            }, DeviceAuthLimiter::Operation::AccountLogin);
        return [this, hdl, identity, source_address, controller, record, result, reply,
                complete]() mutable {
          if (hdl.expired() || transmission_manager_->GetUserId(hdl) != identity) return;
          // 管理员可能在哈希计算期间新增了风控规则。
          const auto current = device_db_manager_->PasswordRiskDelay(source_address, controller);
          if (!current || *current > 0) {
            reply["error_code"] = current ? "AUTHENTICATION_THROTTLED" : "CREDENTIAL_SERVICE_BUSY";
            reply["retry_after"] = current.value_or(1);
          } else if (result.authenticated && record) {
            LOG_INFO("[{}] signed in to account [{}]", identity, record->username);
            complete(reply, record->account_id, record->username);
            return;
          } else if (result.retry_after > 0) {
            reply["error_code"] = "AUTHENTICATION_THROTTLED";
            reply["retry_after"] = result.retry_after;
          } else {
            reply["error_code"] = "AUTHENTICATION_FAILED";
          }
          send_msg_(hdl, reply);
        };
      },
      dispatch);
  return true;
}

bool SignalNegotiation::AccountAuthorizesJoin(websocketpp::connection_hdl hdl,
                                              const std::string& user_id,
                                              const std::string& transmission_id,
                                              const std::string& password,
                                              const std::string& source_address) {
  const auto controller = transmission_manager_->GetVerifiedDeviceId(hdl);
  const auto manual = device_db_manager_->PasswordRiskDelay(source_address, controller);
  if (!manual || *manual != 0) return false;
  const std::string prefix = account_policy::kJoinPrefix;
  if (password.rfind(prefix, 0) == 0) {
    // 令牌方式：任何客户端（移动端、Web、CLI、未启用设备密钥的桌面端）均可使用。
    const auto session = device_db_manager_->VerifyAccountSession(password.substr(prefix.size()));
    const auto target = device_db_manager_->ReadDeviceAccount(transmission_id);
    return session && target && session->account_id == target->account_id &&
           controller != transmission_id;
  }
  // 设备密钥方式（可选）：控制端 C-B 经密钥验证，且 B 与目标在同一账号下。
  return password.empty() && !controller.empty() && user_id == "C-" + controller &&
         device_db_manager_->SameAccount(controller, transmission_id);
}
