#include <algorithm>
#include <cctype>
#include <memory>

#include "controller_identity.h"
#include "log.h"
#include "signal_negotiation.h"

namespace {
constexpr size_t kMinUsername = 3, kMaxUsername = 32;
constexpr size_t kMinPassword = 8, kMaxPassword = 128;
constexpr size_t kMaxDeviceName = 64;

// 用户名不区分大小写，统一按小写存储和比较。
bool NormalizeUsername(const std::string& input, std::string& username) {
  if (input.size() < kMinUsername || input.size() > kMaxUsername) return false;
  username.clear();
  for (const unsigned char c : input) {
    if (std::isalnum(c) || c == '_' || c == '.' || c == '-' || c == '@')
      username += static_cast<char>(std::tolower(c));
    else
      return false;
  }
  return true;
}

bool ValidAccountPassword(const std::string& password) {
  return password.size() >= kMinPassword && password.size() <= kMaxPassword &&
         password.find('\0') == std::string::npos;
}

// 设备名仅用于展示：去掉控制字符并截断到上限（不截断 UTF-8 多字节序列中间）。
std::string SanitizeDeviceName(const json& request) {
  const auto it = request.find("device_name");
  if (it == request.end() || !it->is_string()) return {};
  std::string result;
  for (const unsigned char c : it->get_ref<const std::string&>()) {
    if (c < 0x20 || c == 0x7f) continue;
    result += static_cast<char>(c);
  }
  if (result.size() > kMaxDeviceName) {
    size_t end = kMaxDeviceName;
    while (end > 0 && (static_cast<unsigned char>(result[end]) & 0xc0) == 0x80) --end;
    result.resize(end);
  }
  return result;
}
}  // namespace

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

  // 账号只绑定通过 Ed25519 设备密钥验证的持久设备，密码登录的旧客户端不支持。
  const auto device_id = transmission_manager_->GetVerifiedDeviceId(hdl);
  if (hdl.expired() || device_id.empty() || IsTemporaryControllerId(device_id))
    return fail("DEVICE_KEY_REQUIRED");

  if (type == "account_logout") {
    if (!device_db_manager_->UnbindAccountDevice(device_id)) return fail("SERVER_ERROR");
    LOG_INFO("Device [{}] signed out of its account", device_id);
    reply["status"] = "success";
    send_msg_(hdl, reply);
    return true;
  }

  if (type == "account_devices") {
    reply["status"] = "success";
    reply["devices"] = json::array();
    const auto account = device_db_manager_->ReadDeviceAccount(device_id);
    reply["logged_in"] = account.has_value();
    if (account) {
      reply["username"] = account->username;
      const auto name = SanitizeDeviceName(j);
      if (!name.empty()) device_db_manager_->UpdateAccountDeviceName(device_id, name);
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

  if (type != "account_login" && type != "account_register") return false;
  const bool registration = type == "account_register";
  std::string username;
  if (!j.contains("username") || !j["username"].is_string() ||
      !NormalizeUsername(j["username"].get<std::string>(), username))
    return fail("INVALID_USERNAME");
  if (!j.contains("password") || !j["password"].is_string() ||
      !ValidAccountPassword(j["password"].get_ref<const std::string&>()))
    return fail(registration ? "INVALID_PASSWORD" : "AUTHENTICATION_FAILED");
  if (registration && !account_registration_) return fail("REGISTRATION_DISABLED");
  const auto password = j["password"].get<std::string>();
  const auto device_name = SanitizeDeviceName(j);
  reply["username"] = username;

  if (registration) {
    // 注册只做一次 Argon2id 哈希，仍受每个来源的凭据计算配额约束。
    RunCredentialWork(hdl, source_address, reply,
        [this, hdl, device_id, username, password, device_name,
         reply]() -> std::function<void()> {
          const auto record = DevicePassword::Hash(password);
          return [this, hdl, device_id, username, device_name, record, reply]() mutable {
            if (hdl.expired() || transmission_manager_->GetVerifiedDeviceId(hdl) != device_id)
              return;
            int64_t account_id = 0;
            const auto created = record
                ? device_db_manager_->CreateAccount(username, *record, &account_id)
                : AccountCreateResult::Failed;
            if (created == AccountCreateResult::Exists) {
              reply["error_code"] = "ACCOUNT_EXISTS";
            } else if (created != AccountCreateResult::Created ||
                       !device_db_manager_->BindAccountDevice(account_id, device_id, device_name)) {
              reply["error_code"] = "SERVER_ERROR";
            } else {
              LOG_INFO("Account [{}] registered by device [{}]", username, device_id);
              reply["status"] = "success";
            }
            send_msg_(hdl, reply);
          };
        },
        dispatch);
    return true;
  }

  // 登录失败预算复用设备密码的限流器：来源为已验证设备，目标为账号名。
  const auto principal = json::array({"controller", device_id});
  const auto source_key = principal.dump();
  auto pair = principal;
  pair.push_back("account:" + username);
  const auto pair_key = pair.dump();
  const auto manual = device_db_manager_->PasswordRiskDelay(source_address, device_id);
  const int retry_after = std::max(manual.value_or(1),
      device_auth_limiter_->CooldownRemaining(source_key, pair_key));
  if (!manual || retry_after > 0) {
    reply["retry_after"] = retry_after;
    return fail(manual ? "AUTHENTICATION_THROTTLED" : "CREDENTIAL_SERVICE_BUSY");
  }
  const auto record = device_db_manager_->ReadAccount(username);
  RunCredentialWork(hdl, source_address, reply,
      [this, hdl, source_address, device_id, password, record, source_key,
       pair_key, device_name, reply]() -> std::function<void()> {
        // 账号不存在时也执行一次等价的 Argon2id 计算，避免泄露用户名是否存在。
        std::optional<DevicePasswordRecord> stored;
        if (record) stored = record->password;
        const auto result = device_auth_limiter_->Verify(source_key, pair_key, [&] {
              return DevicePassword::Verify(stored, password).has_value() && record.has_value();
            }, DeviceAuthLimiter::Operation::AccountLogin);
        return [this, hdl, source_address, device_id, record, result, device_name,
                reply]() mutable {
          if (hdl.expired() || transmission_manager_->GetVerifiedDeviceId(hdl) != device_id)
            return;
          // 管理员可能在哈希计算期间新增了风控规则。
          const auto current = device_db_manager_->PasswordRiskDelay(source_address, device_id);
          if (!current || *current > 0) {
            reply["error_code"] = current ? "AUTHENTICATION_THROTTLED" : "CREDENTIAL_SERVICE_BUSY";
            reply["retry_after"] = current.value_or(1);
          } else if (result.authenticated && record) {
            if (device_db_manager_->BindAccountDevice(record->account_id, device_id, device_name)) {
              LOG_INFO("Device [{}] signed in to account [{}]", device_id, record->username);
              reply["status"] = "success";
              reply["username"] = record->username;
            } else {
              reply["error_code"] = device_db_manager_->ListAccountDevices(record->account_id).size() >=
                      DeviceDBManager::kMaxAccountDevices
                  ? "DEVICE_LIMIT" : "SERVER_ERROR";
            }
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
