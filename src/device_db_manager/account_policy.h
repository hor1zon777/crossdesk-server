/*
 * 账号输入规则：信令与管理后台共用。
 */

#ifndef _ACCOUNT_POLICY_H_
#define _ACCOUNT_POLICY_H_

#include <cctype>
#include <string>

namespace account_policy {
constexpr size_t kMinUsername = 3, kMaxUsername = 32;
constexpr size_t kMinPassword = 8, kMaxPassword = 128;
// 连接密码字段携带账号令牌的前缀：`<设备ID>@acct-v1:<令牌>`。
constexpr char kJoinPrefix[] = "acct-v1:";

// 用户名不区分大小写，统一按小写存储和比较。
inline bool NormalizeUsername(const std::string& input, std::string& username) {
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

inline bool ValidPassword(const std::string& password) {
  return password.size() >= kMinPassword && password.size() <= kMaxPassword &&
         password.find('\0') == std::string::npos;
}
}  // namespace account_policy

#endif
