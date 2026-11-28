#include <algorithm>
#include <chrono>
#include <memory>

#include <openssl/crypto.h>
#include <openssl/rand.h>
#include <openssl/sha.h>

#include <array>

#include "controller_identity.h"
#include "device_db_manager.h"
#include "log.h"

namespace {
using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;

int64_t Now() {
  return std::chrono::duration_cast<std::chrono::seconds>(
      std::chrono::system_clock::now().time_since_epoch()).count();
}

// 只有持久设备身份可以加入账号；临时 Web/CLI 控制端和 C- 连接名不行。
bool PersistentDevice(const std::string& id) {
  return !id.empty() && id.size() <= 128 && id.find('\0') == std::string::npos &&
         id.find('@') == std::string::npos && id.rfind("C-", 0) != 0 &&
         !IsTemporaryControllerId(id) && !IsTemporaryControllerRegistration(id);
}

std::string Text(sqlite3_stmt* stmt, int column) {
  const auto* text = sqlite3_column_text(stmt, column);
  return text ? reinterpret_cast<const char*>(text) : "";
}

Statement Prepare(sqlite3* db, const char* sql) {
  sqlite3_stmt* raw = nullptr;
  if (!db || sqlite3_prepare_v2(db, sql, -1, &raw, nullptr) != SQLITE_OK) {
    if (raw) sqlite3_finalize(raw);
    return Statement(nullptr, sqlite3_finalize);
  }
  return Statement(raw, sqlite3_finalize);
}

void Bind(sqlite3_stmt* stmt, int index, const std::string& value) {
  sqlite3_bind_text(stmt, index, value.c_str(), -1, SQLITE_TRANSIENT);
}

std::string Hex(const unsigned char* bytes, size_t count) {
  constexpr char digits[] = "0123456789abcdef";
  std::string result;
  result.reserve(count * 2);
  for (size_t i = 0; i < count; ++i) {
    result += digits[bytes[i] >> 4];
    result += digits[bytes[i] & 15];
  }
  return result;
}

bool ValidToken(const std::string& token) {
  return token.size() == 64 && std::all_of(token.begin(), token.end(), [](char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
  });
}

std::string Digest(const std::string& token) {
  std::array<unsigned char, SHA256_DIGEST_LENGTH> hash{};
  SHA256(reinterpret_cast<const unsigned char*>(token.data()), token.size(), hash.data());
  return Hex(hash.data(), hash.size());
}

bool Execute(sqlite3* db, const char* sql, int64_t id, const std::string& text = {}) {
  auto stmt = Prepare(db, sql);
  if (!stmt) return false;
  sqlite3_bind_int64(stmt.get(), 1, id);
  if (sqlite3_bind_parameter_count(stmt.get()) >= 2) Bind(stmt.get(), 2, text);
  return sqlite3_step(stmt.get()) == SQLITE_DONE;
}
}  // namespace

std::optional<AccountRecord> DeviceDBManager::ReadAccount(
    const std::string& username) {
  std::lock_guard<std::recursive_mutex> lock(db_mutex_);
  auto stmt = Prepare(db_,
      "SELECT account_id,username,password_salt,password_hash "
      "FROM accounts WHERE username=?;");
  if (!stmt) return std::nullopt;
  Bind(stmt.get(), 1, username);
  if (sqlite3_step(stmt.get()) != SQLITE_ROW) return std::nullopt;
  AccountRecord record;
  record.account_id = sqlite3_column_int64(stmt.get(), 0);
  record.username = Text(stmt.get(), 1);
  record.password = {Text(stmt.get(), 2), Text(stmt.get(), 3)};
  return record;
}

AccountCreateResult DeviceDBManager::CreateAccount(
    const std::string& username, const DevicePasswordRecord& record,
    int64_t* account_id) {
  std::lock_guard<std::recursive_mutex> lock(db_mutex_);
  auto stmt = Prepare(db_,
      "INSERT INTO accounts(username,password_salt,password_hash,created_at) "
      "VALUES(?1,?2,?3,?4) ON CONFLICT(username) DO NOTHING;");
  if (!stmt) return AccountCreateResult::Failed;
  Bind(stmt.get(), 1, username);
  Bind(stmt.get(), 2, record.salt);
  Bind(stmt.get(), 3, record.hash);
  sqlite3_bind_int64(stmt.get(), 4, Now());
  if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
    LOG_ERROR("Failed to create account: {}", sqlite3_errmsg(db_));
    return AccountCreateResult::Failed;
  }
  if (sqlite3_changes(db_) != 1) return AccountCreateResult::Exists;
  if (account_id) *account_id = sqlite3_last_insert_rowid(db_);
  return AccountCreateResult::Created;
}

bool DeviceDBManager::BindAccountDevice(int64_t account_id,
                                        const std::string& device_id,
                                        const std::string& device_name) {
  if (account_id <= 0 || !PersistentDevice(device_id)) return false;
  std::lock_guard<std::recursive_mutex> lock(db_mutex_);
  if (sqlite3_exec(db_, "BEGIN IMMEDIATE;", nullptr, nullptr, nullptr) != SQLITE_OK)
    return false;
  bool ok = false;
  {
    auto count = Prepare(db_,
        "SELECT COUNT(*) FROM account_devices WHERE account_id=?1 AND device_id<>?2;");
    if (count) {
      sqlite3_bind_int64(count.get(), 1, account_id);
      Bind(count.get(), 2, device_id);
      if (sqlite3_step(count.get()) == SQLITE_ROW &&
          static_cast<size_t>(sqlite3_column_int64(count.get(), 0)) < kMaxAccountDevices) {
        auto insert = Prepare(db_,
            "INSERT INTO account_devices(device_id,account_id,device_name,bound_at) "
            "SELECT ?1,?2,?3,?4 WHERE EXISTS (SELECT 1 FROM devices WHERE device_id=?1) "
            "AND EXISTS (SELECT 1 FROM accounts WHERE account_id=?2) "
            "ON CONFLICT(device_id) DO UPDATE SET account_id=excluded.account_id,"
            "device_name=excluded.device_name,bound_at=excluded.bound_at;");
        if (insert) {
          Bind(insert.get(), 1, device_id);
          sqlite3_bind_int64(insert.get(), 2, account_id);
          Bind(insert.get(), 3, device_name);
          sqlite3_bind_int64(insert.get(), 4, Now());
          ok = sqlite3_step(insert.get()) == SQLITE_DONE && sqlite3_changes(db_) == 1;
        }
      }
    }
  }
  if (ok && sqlite3_exec(db_, "COMMIT;", nullptr, nullptr, nullptr) == SQLITE_OK)
    return true;
  sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
  return false;
}

bool DeviceDBManager::UnbindAccountDevice(const std::string& device_id) {
  if (!PersistentDevice(device_id)) return false;
  std::lock_guard<std::recursive_mutex> lock(db_mutex_);
  auto stmt = Prepare(db_, "DELETE FROM account_devices WHERE device_id=?;");
  if (!stmt) return false;
  Bind(stmt.get(), 1, device_id);
  return sqlite3_step(stmt.get()) == SQLITE_DONE;
}

bool DeviceDBManager::UpdateAccountDeviceName(const std::string& device_id,
                                              const std::string& device_name) {
  if (!PersistentDevice(device_id)) return false;
  std::lock_guard<std::recursive_mutex> lock(db_mutex_);
  auto stmt = Prepare(db_,
      "UPDATE account_devices SET device_name=?2 "
      "WHERE device_id=?1 AND device_name<>?2;");
  if (!stmt) return false;
  Bind(stmt.get(), 1, device_id);
  Bind(stmt.get(), 2, device_name);
  return sqlite3_step(stmt.get()) == SQLITE_DONE;
}

std::optional<DeviceAccount> DeviceDBManager::ReadDeviceAccount(
    const std::string& device_id) {
  if (!PersistentDevice(device_id)) return std::nullopt;
  std::lock_guard<std::recursive_mutex> lock(db_mutex_);
  auto stmt = Prepare(db_,
      "SELECT a.account_id,a.username FROM account_devices d "
      "JOIN accounts a ON a.account_id=d.account_id WHERE d.device_id=?;");
  if (!stmt) return std::nullopt;
  Bind(stmt.get(), 1, device_id);
  if (sqlite3_step(stmt.get()) != SQLITE_ROW) return std::nullopt;
  return DeviceAccount{sqlite3_column_int64(stmt.get(), 0), Text(stmt.get(), 1), device_id};
}

bool DeviceDBManager::SameAccount(const std::string& device_a,
                                  const std::string& device_b) {
  if (device_a == device_b || !PersistentDevice(device_a) ||
      !PersistentDevice(device_b))
    return false;
  std::lock_guard<std::recursive_mutex> lock(db_mutex_);
  auto stmt = Prepare(db_,
      "SELECT 1 FROM account_devices a JOIN account_devices b "
      "ON a.account_id=b.account_id JOIN accounts x ON x.account_id=a.account_id "
      "WHERE a.device_id=?1 AND b.device_id=?2;");
  if (!stmt) return false;
  Bind(stmt.get(), 1, device_a);
  Bind(stmt.get(), 2, device_b);
  return sqlite3_step(stmt.get()) == SQLITE_ROW;
}

std::vector<AccountDeviceInfo> DeviceDBManager::ListAccountDevices(
    int64_t account_id) {
  std::vector<AccountDeviceInfo> result;
  std::lock_guard<std::recursive_mutex> lock(db_mutex_);
  auto stmt = Prepare(db_,
      "SELECT d.device_id,d.device_name,COALESCE(p.client_platform,''),"
      "COALESCE(p.client_version,''),COALESCE(p.online,0),d.bound_at "
      "FROM account_devices d LEFT JOIN device_presence p ON p.device_id=d.device_id "
      "WHERE d.account_id=? ORDER BY COALESCE(p.online,0) DESC, d.bound_at ASC LIMIT ?;");
  if (!stmt) return result;
  sqlite3_bind_int64(stmt.get(), 1, account_id);
  sqlite3_bind_int64(stmt.get(), 2, static_cast<int64_t>(kMaxAccountDevices));
  while (sqlite3_step(stmt.get()) == SQLITE_ROW) {
    AccountDeviceInfo info;
    info.device_id = Text(stmt.get(), 0);
    info.device_name = Text(stmt.get(), 1);
    info.client_platform = Text(stmt.get(), 2);
    info.client_version = Text(stmt.get(), 3);
    info.online = sqlite3_column_int(stmt.get(), 4) != 0;
    info.bound_at = sqlite3_column_int64(stmt.get(), 5);
    result.push_back(std::move(info));
  }
  return result;
}

std::optional<AccountSession> DeviceDBManager::IssueAccountSession(
    int64_t account_id, const std::string& device_id, const std::string& client) {
  if (account_id <= 0 || (!device_id.empty() && !PersistentDevice(device_id)))
    return std::nullopt;
  std::array<unsigned char, 32> random{};
  if (RAND_priv_bytes(random.data(), random.size()) != 1) return std::nullopt;
  const auto now = Now();
  AccountSession session{Hex(random.data(), random.size()), now + kAccountSessionSeconds};
  OPENSSL_cleanse(random.data(), random.size());
  std::lock_guard<std::recursive_mutex> lock(db_mutex_);
  if (sqlite3_exec(db_, "BEGIN IMMEDIATE;", nullptr, nullptr, nullptr) != SQLITE_OK)
    return std::nullopt;
  bool ok = false;
  {
    auto insert = Prepare(db_,
        "INSERT INTO account_sessions(token_hash,account_id,device_id,client,"
        "created_at,expires_at,last_used_at) "
        "SELECT ?1,?2,?3,?4,?5,?6,?5 WHERE EXISTS "
        "(SELECT 1 FROM accounts WHERE account_id=?2);");
    if (insert) {
      Bind(insert.get(), 1, Digest(session.token));
      sqlite3_bind_int64(insert.get(), 2, account_id);
      Bind(insert.get(), 3, device_id);
      Bind(insert.get(), 4, client);
      sqlite3_bind_int64(insert.get(), 5, now);
      sqlite3_bind_int64(insert.get(), 6, session.expires_at);
      ok = sqlite3_step(insert.get()) == SQLITE_DONE && sqlite3_changes(db_) == 1;
    }
    // 每个账号保留最近的会话，超出上限时淘汰最早的令牌。
    auto prune = Prepare(db_,
        "DELETE FROM account_sessions WHERE account_id=?1 AND (expires_at<=?2 OR "
        "token_hash NOT IN (SELECT token_hash FROM account_sessions WHERE account_id=?1 "
        "ORDER BY created_at DESC, rowid DESC LIMIT ?3));");
    if (ok && prune) {
      sqlite3_bind_int64(prune.get(), 1, account_id);
      sqlite3_bind_int64(prune.get(), 2, now);
      sqlite3_bind_int64(prune.get(), 3, static_cast<int64_t>(kMaxAccountSessions));
      ok = sqlite3_step(prune.get()) == SQLITE_DONE;
    }
  }
  if (ok && sqlite3_exec(db_, "COMMIT;", nullptr, nullptr, nullptr) == SQLITE_OK)
    return session;
  sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
  return std::nullopt;
}

std::optional<DeviceAccount> DeviceDBManager::VerifyAccountSession(
    const std::string& token) {
  if (!ValidToken(token)) return std::nullopt;
  const auto digest = Digest(token);
  const auto now = Now();
  std::lock_guard<std::recursive_mutex> lock(db_mutex_);
  auto stmt = Prepare(db_,
      "SELECT s.token_hash,s.account_id,a.username,s.device_id,s.expires_at,s.last_used_at "
      "FROM account_sessions s JOIN accounts a ON a.account_id=s.account_id "
      "WHERE s.token_hash=?;");
  if (!stmt) return std::nullopt;
  Bind(stmt.get(), 1, digest);
  if (sqlite3_step(stmt.get()) != SQLITE_ROW) return std::nullopt;
  const auto stored = Text(stmt.get(), 0);
  if (stored.size() != digest.size() ||
      CRYPTO_memcmp(stored.data(), digest.data(), digest.size()) != 0 ||
      sqlite3_column_int64(stmt.get(), 4) <= now)
    return std::nullopt;
  DeviceAccount account{sqlite3_column_int64(stmt.get(), 1), Text(stmt.get(), 2),
                        Text(stmt.get(), 3)};
  const auto last_used = sqlite3_column_int64(stmt.get(), 5);
  stmt.reset();
  // 每天最多写一次最近使用时间，避免每次连接都写 WAL。
  if (now - last_used >= 24 * 60 * 60) {
    auto touch = Prepare(db_, "UPDATE account_sessions SET last_used_at=?2 WHERE token_hash=?1;");
    if (touch) {
      Bind(touch.get(), 1, digest);
      sqlite3_bind_int64(touch.get(), 2, now);
      sqlite3_step(touch.get());
    }
  }
  return account;
}

bool DeviceDBManager::RevokeAccountSession(const std::string& token) {
  if (!ValidToken(token)) return false;
  std::lock_guard<std::recursive_mutex> lock(db_mutex_);
  auto stmt = Prepare(db_, "DELETE FROM account_sessions WHERE token_hash=?;");
  if (!stmt) return false;
  Bind(stmt.get(), 1, Digest(token));
  return sqlite3_step(stmt.get()) == SQLITE_DONE;
}

bool DeviceDBManager::RevokeAccountSessions(int64_t account_id,
                                            const std::string& keep_token) {
  std::lock_guard<std::recursive_mutex> lock(db_mutex_);
  return Execute(db_,
      "DELETE FROM account_sessions WHERE account_id=?1 AND token_hash<>?2;",
      account_id, ValidToken(keep_token) ? Digest(keep_token) : std::string());
}

bool DeviceDBManager::RevokeDeviceAccountSessions(const std::string& device_id) {
  if (!PersistentDevice(device_id)) return false;
  std::lock_guard<std::recursive_mutex> lock(db_mutex_);
  auto stmt = Prepare(db_, "DELETE FROM account_sessions WHERE device_id=?;");
  if (!stmt) return false;
  Bind(stmt.get(), 1, device_id);
  return sqlite3_step(stmt.get()) == SQLITE_DONE;
}

bool DeviceDBManager::UpdateAccountPassword(int64_t account_id,
                                            const DevicePasswordRecord& expected,
                                            const DevicePasswordRecord& replacement) {
  std::lock_guard<std::recursive_mutex> lock(db_mutex_);
  auto stmt = Prepare(db_,
      "UPDATE accounts SET password_salt=?2,password_hash=?3 "
      "WHERE account_id=?1 AND password_salt=?4 AND password_hash=?5;");
  if (!stmt) return false;
  sqlite3_bind_int64(stmt.get(), 1, account_id);
  Bind(stmt.get(), 2, replacement.salt);
  Bind(stmt.get(), 3, replacement.hash);
  Bind(stmt.get(), 4, expected.salt);
  Bind(stmt.get(), 5, expected.hash);
  return sqlite3_step(stmt.get()) == SQLITE_DONE && sqlite3_changes(db_) == 1;
}

bool DeviceDBManager::SetAccountPassword(int64_t account_id,
                                         const DevicePasswordRecord& record) {
  std::lock_guard<std::recursive_mutex> lock(db_mutex_);
  auto stmt = Prepare(db_,
      "UPDATE accounts SET password_salt=?2,password_hash=?3 WHERE account_id=?1;");
  if (!stmt) return false;
  sqlite3_bind_int64(stmt.get(), 1, account_id);
  Bind(stmt.get(), 2, record.salt);
  Bind(stmt.get(), 3, record.hash);
  return sqlite3_step(stmt.get()) == SQLITE_DONE && sqlite3_changes(db_) == 1;
}

namespace {
// 账号列表的统计列；搜索匹配用户名（包含）或绑定设备 ID（精确）。
constexpr char kAccountSummarySelect[] =
    "SELECT a.account_id,a.username,a.created_at,"
    "(SELECT COUNT(*) FROM account_devices d WHERE d.account_id=a.account_id),"
    "(SELECT COUNT(*) FROM account_devices d JOIN device_presence p "
    "ON p.device_id=d.device_id WHERE d.account_id=a.account_id AND p.online=1),"
    "(SELECT COUNT(*) FROM account_sessions s WHERE s.account_id=a.account_id "
    "AND s.expires_at>CAST(strftime('%s','now') AS INTEGER)) FROM accounts a ";
constexpr char kAccountSearch[] =
    "WHERE (?1='' OR instr(a.username, lower(?1))>0 OR EXISTS "
    "(SELECT 1 FROM account_devices d WHERE d.account_id=a.account_id AND d.device_id=?1)) ";

AccountSummary ReadSummary(sqlite3_stmt* stmt) {
  AccountSummary summary;
  summary.account_id = sqlite3_column_int64(stmt, 0);
  summary.username = Text(stmt, 1);
  summary.created_at = sqlite3_column_int64(stmt, 2);
  summary.device_count = sqlite3_column_int64(stmt, 3);
  summary.online_count = sqlite3_column_int64(stmt, 4);
  summary.session_count = sqlite3_column_int64(stmt, 5);
  return summary;
}
}  // namespace

std::vector<AccountSummary> DeviceDBManager::ListAccounts(size_t limit, size_t offset,
                                                          const std::string& search) {
  std::vector<AccountSummary> result;
  std::lock_guard<std::recursive_mutex> lock(db_mutex_);
  const std::string sql = std::string(kAccountSummarySelect) + kAccountSearch +
                          "ORDER BY a.account_id DESC LIMIT ?2 OFFSET ?3;";
  auto stmt = Prepare(db_, sql.c_str());
  if (!stmt) return result;
  Bind(stmt.get(), 1, search);
  sqlite3_bind_int64(stmt.get(), 2, static_cast<int64_t>(limit));
  sqlite3_bind_int64(stmt.get(), 3, static_cast<int64_t>(offset));
  while (sqlite3_step(stmt.get()) == SQLITE_ROW) result.push_back(ReadSummary(stmt.get()));
  return result;
}

int64_t DeviceDBManager::CountAccounts(const std::string& search) {
  std::lock_guard<std::recursive_mutex> lock(db_mutex_);
  const std::string sql = std::string("SELECT COUNT(*) FROM accounts a ") + kAccountSearch + ";";
  auto stmt = Prepare(db_, sql.c_str());
  if (!stmt) return -1;
  Bind(stmt.get(), 1, search);
  return sqlite3_step(stmt.get()) == SQLITE_ROW ? sqlite3_column_int64(stmt.get(), 0) : -1;
}

std::optional<AccountSummary> DeviceDBManager::ReadAccountSummary(int64_t account_id) {
  std::lock_guard<std::recursive_mutex> lock(db_mutex_);
  const std::string sql = std::string(kAccountSummarySelect) + "WHERE a.account_id=?;";
  auto stmt = Prepare(db_, sql.c_str());
  if (!stmt) return std::nullopt;
  sqlite3_bind_int64(stmt.get(), 1, account_id);
  if (sqlite3_step(stmt.get()) != SQLITE_ROW) return std::nullopt;
  return ReadSummary(stmt.get());
}

bool DeviceDBManager::UnbindAccountDevices(int64_t account_id) {
  std::lock_guard<std::recursive_mutex> lock(db_mutex_);
  return Execute(db_, "DELETE FROM account_devices WHERE account_id=?1;", account_id);
}

bool DeviceDBManager::DeleteAccount(int64_t account_id) {
  std::lock_guard<std::recursive_mutex> lock(db_mutex_);
  if (sqlite3_exec(db_, "BEGIN IMMEDIATE;", nullptr, nullptr, nullptr) != SQLITE_OK)
    return false;
  const bool ok =
      Execute(db_, "DELETE FROM account_sessions WHERE account_id=?1;", account_id) &&
      Execute(db_, "DELETE FROM account_devices WHERE account_id=?1;", account_id) &&
      Execute(db_, "DELETE FROM accounts WHERE account_id=?1;", account_id) &&
      sqlite3_changes(db_) == 1;
  if (ok && sqlite3_exec(db_, "COMMIT;", nullptr, nullptr, nullptr) == SQLITE_OK) return true;
  sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
  return false;
}
