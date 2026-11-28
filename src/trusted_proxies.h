/*
 * 受信反向代理：来自这些地址的连接，按 X-Forwarded-For / X-Real-IP
 * 还原真实客户端 IP，供限流、审计与登录风控使用。
 */

#ifndef CROSSDESK_TRUSTED_PROXIES_H
#define CROSSDESK_TRUSTED_PROXIES_H

#include <array>
#include <string>
#include <vector>

class TrustedProxies {
 public:
  // 逗号或空白分隔的 IP / CIDR 列表，例如 "127.0.0.1,::1,172.16.0.0/12"。
  // 格式非法时抛出 std::invalid_argument。
  static TrustedProxies Parse(const std::string& spec);

  bool empty() const { return networks_.empty(); }
  bool Contains(const std::string& address) const;

  // 从右向左跳过受信代理，返回第一个非代理地址；X-Forwarded-For 缺失时
  // 使用 X-Real-IP。没有可用的合法地址时返回空字符串。
  std::string ResolveClient(const std::string& forwarded_for,
                            const std::string& real_ip) const;

  std::string Describe() const;

 private:
  struct Network {
    bool v6 = false;
    std::array<unsigned char, 16> bytes{};
    unsigned prefix = 0;
    std::string text;
  };
  std::vector<Network> networks_;
};

// 解析并规范化 IP 文本（去掉方括号 / IPv4 端口，IPv4 映射地址转为 IPv4）。
// 非法时返回空字符串。
std::string NormalizeIpAddress(const std::string& text);

#endif
