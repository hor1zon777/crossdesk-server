#include "trusted_proxies.h"

#include <algorithm>
#include <asio/ip/address.hpp>
#include <stdexcept>

namespace {

std::string Trim(const std::string& text) {
  const auto begin = text.find_first_not_of(" \t");
  if (begin == std::string::npos) return "";
  const auto end = text.find_last_not_of(" \t");
  return text.substr(begin, end - begin + 1);
}

bool ParseAddress(const std::string& text, asio::ip::address* out) {
  asio::error_code ec;
  auto address = asio::ip::make_address(text, ec);
  if (ec) return false;
  if (address.is_v6() && address.to_v6().is_v4_mapped())
    address = asio::ip::make_address_v4(asio::ip::v4_mapped, address.to_v6());
  *out = address;
  return true;
}

std::array<unsigned char, 16> Bytes(const asio::ip::address& address) {
  std::array<unsigned char, 16> out{};
  if (address.is_v4()) {
    const auto v4 = address.to_v4().to_bytes();
    std::copy(v4.begin(), v4.end(), out.begin());
  } else {
    const auto v6 = address.to_v6().to_bytes();
    std::copy(v6.begin(), v6.end(), out.begin());
  }
  return out;
}

}  // namespace

std::string NormalizeIpAddress(const std::string& raw) {
  auto text = Trim(raw);
  if (!text.empty() && text.front() == '[') {
    // [IPv6] 或 [IPv6]:port
    const auto close = text.find(']');
    if (close == std::string::npos) return "";
    text = text.substr(1, close - 1);
  } else if (std::count(text.begin(), text.end(), ':') == 1) {
    text = text.substr(0, text.find(':'));  // IPv4:port
  }
  asio::ip::address address;
  if (text.empty() || !ParseAddress(text, &address)) return "";
  return address.to_string();
}

TrustedProxies TrustedProxies::Parse(const std::string& spec) {
  TrustedProxies result;
  std::string token;
  auto flush = [&] {
    if (token.empty()) return;
    Network network;
    network.text = token;
    auto address_text = token;
    const auto slash = token.find('/');
    asio::ip::address address;
    if (slash != std::string::npos) address_text = token.substr(0, slash);
    if (!ParseAddress(address_text, &address))
      throw std::invalid_argument("invalid trusted proxy address: " + token);
    network.v6 = address.is_v6();
    network.bytes = Bytes(address);
    const unsigned max_prefix = network.v6 ? 128 : 32;
    network.prefix = max_prefix;
    if (slash != std::string::npos) {
      const auto prefix = token.substr(slash + 1);
      if (prefix.empty() || prefix.size() > 3 ||
          prefix.find_first_not_of("0123456789") != std::string::npos ||
          std::stoul(prefix) > max_prefix)
        throw std::invalid_argument("invalid trusted proxy prefix: " + token);
      network.prefix = static_cast<unsigned>(std::stoul(prefix));
    }
    result.networks_.push_back(network);
    token.clear();
  };
  for (char ch : spec) {
    if (ch == ',' || ch == ' ' || ch == '\t' || ch == ';') {
      flush();
    } else {
      token.push_back(ch);
    }
  }
  flush();
  return result;
}

bool TrustedProxies::Contains(const std::string& text) const {
  asio::ip::address address;
  if (networks_.empty() || !ParseAddress(Trim(text), &address)) return false;
  const bool v6 = address.is_v6();
  const auto bytes = Bytes(address);
  for (const auto& network : networks_) {
    if (network.v6 != v6) continue;
    unsigned bits = network.prefix;
    size_t index = 0;
    bool match = true;
    for (; bits >= 8; bits -= 8, ++index) {
      if (bytes[index] != network.bytes[index]) {
        match = false;
        break;
      }
    }
    if (match && bits) {
      const unsigned char mask = static_cast<unsigned char>(0xff << (8 - bits));
      match = (bytes[index] & mask) == (network.bytes[index] & mask);
    }
    if (match) return true;
  }
  return false;
}

std::string TrustedProxies::ResolveClient(const std::string& forwarded_for,
                                          const std::string& real_ip) const {
  std::vector<std::string> hops;
  size_t start = 0;
  while (start <= forwarded_for.size()) {
    auto end = forwarded_for.find(',', start);
    if (end == std::string::npos) end = forwarded_for.size();
    const auto hop = Trim(forwarded_for.substr(start, end - start));
    if (!hop.empty()) hops.push_back(hop);
    start = end + 1;
  }
  std::string leftmost;
  for (auto it = hops.rbegin(); it != hops.rend(); ++it) {
    const auto address = NormalizeIpAddress(*it);
    if (address.empty()) return "";  // 无法信任更靠左的内容
    if (!Contains(address)) return address;
    leftmost = address;
  }
  if (!leftmost.empty()) return leftmost;  // 整条链都是受信代理
  return NormalizeIpAddress(real_ip);
}

std::string TrustedProxies::Describe() const {
  if (networks_.empty()) return "(none)";
  std::string out;
  for (const auto& network : networks_) {
    if (!out.empty()) out += ",";
    out += network.text;
  }
  return out;
}
