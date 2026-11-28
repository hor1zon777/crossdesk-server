#include "trusted_proxies.h"

#include <iostream>
#include <stdexcept>
#include <string>

int main() {
  int failures = 0;
  auto expect = [&failures](bool condition, const std::string& message) {
    if (!condition) {
      std::cerr << "FAIL: " << message << std::endl;
      ++failures;
    }
  };

  // 地址规范化
  expect(NormalizeIpAddress(" 203.0.113.5 ") == "203.0.113.5", "trim IPv4");
  expect(NormalizeIpAddress("203.0.113.5:4433") == "203.0.113.5",
         "strip IPv4 port");
  expect(NormalizeIpAddress("[2001:db8::1]:443") == "2001:db8::1",
         "strip bracketed IPv6 port");
  expect(NormalizeIpAddress("::ffff:198.51.100.2") == "198.51.100.2",
         "IPv4-mapped becomes IPv4");
  expect(NormalizeIpAddress("unknown").empty(), "reject non-IP");
  expect(NormalizeIpAddress("").empty(), "reject empty");

  // 列表与 CIDR 匹配
  const auto proxies =
      TrustedProxies::Parse("127.0.0.1, ::1;172.16.0.0/12 10.1.2.128/25");
  expect(proxies.Contains("127.0.0.1"), "exact IPv4");
  expect(proxies.Contains("::1"), "exact IPv6");
  expect(proxies.Contains("::ffff:127.0.0.1"), "mapped loopback");
  expect(proxies.Contains("172.31.255.1"), "inside /12");
  expect(!proxies.Contains("172.32.0.1"), "outside /12");
  expect(proxies.Contains("10.1.2.200"), "inside /25");
  expect(!proxies.Contains("10.1.2.100"), "outside /25");
  expect(!proxies.Contains("127.0.0.2"), "host entry is /32");
  expect(!proxies.Contains("garbage"), "invalid address never trusted");
  expect(TrustedProxies::Parse("").empty(), "empty spec");
  expect(TrustedProxies::Parse("0.0.0.0/0").Contains("8.8.8.8"),
         "/0 trusts everything");

  bool threw = false;
  try {
    TrustedProxies::Parse("127.0.0.1/33");
  } catch (const std::invalid_argument&) {
    threw = true;
  }
  expect(threw, "reject oversized prefix");
  threw = false;
  try {
    TrustedProxies::Parse("proxy.local");
  } catch (const std::invalid_argument&) {
    threw = true;
  }
  expect(threw, "reject hostname");

  // 真实客户端解析
  expect(proxies.ResolveClient("198.51.100.7", "") == "198.51.100.7",
         "single hop");
  expect(proxies.ResolveClient("1.1.1.1, 198.51.100.7, 172.20.0.3", "") ==
             "198.51.100.7",
         "skip trusted hops from the right, ignore spoofed left part");
  expect(proxies.ResolveClient("", "198.51.100.8") == "198.51.100.8",
         "X-Real-IP fallback");
  expect(proxies.ResolveClient("198.51.100.7", "198.51.100.8") ==
             "198.51.100.7",
         "X-Forwarded-For preferred");
  expect(proxies.ResolveClient("garbage, 198.51.100.7", "") == "198.51.100.7",
         "invalid hop left of client is ignored");
  expect(proxies.ResolveClient("198.51.100.7, garbage", "").empty(),
         "invalid nearest hop rejects header");
  expect(proxies.ResolveClient("127.0.0.1", "") == "127.0.0.1",
         "all-trusted chain yields leftmost");
  expect(proxies.ResolveClient("", "").empty(), "no headers");

  if (failures > 0) {
    std::cerr << failures << " failure(s)" << std::endl;
    return 1;
  }
  std::cout << "trusted_proxies_test passed" << std::endl;
  return 0;
}
