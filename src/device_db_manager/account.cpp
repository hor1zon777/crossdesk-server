#include <chrono>
#include <memory>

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
  return DeviceAccount{sqlite3_column_int64(stmt.get(), 0), Text(stmt.get(), 1)};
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
