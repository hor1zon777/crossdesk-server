#include "runtime_setup.h"

#include <openssl/rand.h>

#include <asio/connect.hpp>
#include <asio/io_context.hpp>
#include <asio/ip/udp.hpp>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <system_error>

#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "cert_generator.h"

namespace bootstrap {
namespace {

namespace fs = std::filesystem;

std::string Env(const char* name) {
  const char* raw = std::getenv(name);
  return raw ? raw : "";
}

void CreateDirectory(const fs::path& path) {
  std::error_code ec;
  fs::create_directories(path, ec);
  if (ec)
    throw std::runtime_error("cannot create directory " + path.string() +
                             ": " + ec.message());
}

std::string RandomHex(size_t bytes) {
  std::string raw(bytes, '\0');
  if (RAND_bytes(reinterpret_cast<unsigned char*>(&raw[0]),
                 static_cast<int>(bytes)) != 1)
    throw std::runtime_error("secure random generator unavailable");
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(bytes * 2);
  for (unsigned char ch : raw) {
    out.push_back(kHex[ch >> 4]);
    out.push_back(kHex[ch & 0x0f]);
  }
  return out;
}

std::string RandomPassword(size_t length) {
  // 去掉易混淆字符；拒绝采样避免取模偏差。
  static constexpr char kAlphabet[] =
      "abcdefghjkmnpqrstuvwxyzABCDEFGHJKMNPQRSTUVWXYZ23456789";
  constexpr unsigned kSize = sizeof(kAlphabet) - 1;
  constexpr unsigned kLimit = 256 - (256 % kSize);
  std::string out;
  while (out.size() < length) {
    unsigned char byte = 0;
    if (RAND_bytes(&byte, 1) != 1)
      throw std::runtime_error("secure random generator unavailable");
    if (byte < kLimit) out.push_back(kAlphabet[byte % kSize]);
  }
  return out;
}

// 通过“连接”一个公网 UDP 地址取得默认路由的本机地址；UDP connect 不发送数据。
std::string DetectPrimaryLocalAddress() {
  try {
    asio::io_context io;
    asio::ip::udp::socket socket(io);
    socket.connect(asio::ip::udp::endpoint(
        asio::ip::make_address("8.8.8.8"), 53));
    const auto address = socket.local_endpoint().address();
    if (address.is_unspecified() || address.is_loopback()) return "";
    return address.to_string();
  } catch (...) {
    return "";
  }
}

#ifndef _WIN32
bool ParseOwner(const std::string& text, uid_t* uid, gid_t* gid) {
  const auto colon = text.find(':');
  if (colon == std::string::npos || colon == 0 || colon + 1 >= text.size())
    return false;
  auto parse = [](const std::string& part, unsigned long* value) {
    if (part.find_first_not_of("0123456789") != std::string::npos) return false;
    *value = std::strtoul(part.c_str(), nullptr, 10);
    return *value <= 0x7fffffffUL;
  };
  unsigned long u = 0, g = 0;
  if (!parse(text.substr(0, colon), &u) || !parse(text.substr(colon + 1), &g))
    return false;
  *uid = static_cast<uid_t>(u);
  *gid = static_cast<gid_t>(g);
  return true;
}
#endif

// Coturn 以 nobody:nogroup 写日志；其按日文件与服务端共用留存清理。
bool PrepareCoturnLogDir(const fs::path& log_dir) {
  const auto owner = Env("CROSSDESK_COTURN_LOG_OWNER");
  if (owner.empty()) return false;
  const auto dir = log_dir / "coturn";
  std::error_code ec;
  if (fs::is_symlink(fs::symlink_status(dir, ec)))
    throw std::runtime_error("Coturn log directory must not be a symbolic link");
  CreateDirectory(dir);
#ifdef _WIN32
  (void)owner;
#else
  uid_t uid = 0;
  gid_t gid = 0;
  if (!ParseOwner(owner, &uid, &gid))
    throw std::invalid_argument(
        "CROSSDESK_COTURN_LOG_OWNER must be numeric UID:GID");
  if (chown(dir.c_str(), uid, gid) != 0)
    throw std::runtime_error("cannot change owner of " + dir.string());
  if (chmod(dir.c_str(), 0750) != 0)
    throw std::runtime_error("cannot change mode of " + dir.string());
#endif
  return true;
}

}  // namespace

RuntimePaths ResolvePaths(const std::string& data_dir,
                          const std::string& log_dir) {
  const fs::path data(data_dir);
  return {data.string(), fs::path(log_dir).string(), (data / "certs").string(),
          (data / "db" / "crossdesk-server.db").string()};
}

PrepareResult PrepareRuntime(const RuntimePaths& paths, bool tls_enabled) {
  PrepareResult result;
  CreateDirectory(fs::path(paths.db_path).parent_path());
  CreateDirectory(paths.log_dir);
  result.prepared_coturn_log_dir = PrepareCoturnLogDir(paths.log_dir);
  if (!tls_enabled) return result;

  CreateDirectory(paths.certs_dir);
  if (!CertificatesPresent(paths.certs_dir)) {
    const auto host = Env("EXTERNAL_IP");
    if (host.empty())
      throw std::invalid_argument(
          "EXTERNAL_IP must be set to generate the TLS certificate in " +
          paths.certs_dir +
          " (or place api.crossdesk.cn_bundle.crt / api.crossdesk.cn.key "
          "there)");
    // 与旧启动脚本一致：私钥或证书链缺失时重新生成整套证书。
    GenerateCertificates(host, paths.certs_dir, true);
    result.generated_certificates = true;
  }
  return result;
}

std::string BuildConfigTemplate() {
  const auto internal_ip = DetectPrimaryLocalAddress();
  std::string t;
  t += "# CrossDesk Server 配置（由 crossdesk_server --init-config 生成）\n";
  t += "# 单文件运行：crossdesk_server --config 本文件\n";
  t += "# Docker Compose：将本文件保存为 compose.yaml 同目录下的 .env\n";
  t += "# 进程环境变量优先于本文件中的同名配置。\n\n";

  t += "# ---- 必填 ----\n";
  t += "# 公网 IP：用于默认 STUN/TURN 地址及 TLS 自签名证书（公网 IP 直接在网卡上时与 INTERNAL_IP 相同）。\n";
  t += "EXTERNAL_IP=\n";
  t += "# Coturn 监听和中继使用的本机网卡 IP（自动探测，请核对）。\n";
  t += "INTERNAL_IP=" + internal_ip + "\n\n";

  t += "# ---- 信令服务 ----\n";
  t += "CROSSDESK_SERVER_PORT=9099\n";
  t += "CROSSDESK_DATA_DIR=/var/lib/crossdesk\n";
  t += "CROSSDESK_LOG_DIR=/var/log/crossdesk\n";
  t += "# 内置 TLS（WSS / HTTPS）：0 关闭（默认，以明文 WS / HTTP 监听，由反向代理负责 HTTPS），\n";
  t += "# 1 开启（首次启动按 EXTERNAL_IP 在 <数据目录>/certs 生成自签名证书）。\n";
  t += "CROSSDESK_TLS=0\n";
  t += "# 受信反向代理 IP / CIDR（逗号分隔）：来自这些地址的请求按 X-Forwarded-For / X-Real-IP 识别真实客户端 IP。\n";
  t += "CROSSDESK_TRUSTED_PROXIES=127.0.0.1,::1\n";
  t += "# 允许桌面端自助注册账号（1 开启，0 关闭）。\n";
  t += "CROSSDESK_ACCOUNT_REGISTRATION=1\n\n";

  t += "# ---- 管理后台：<反向代理地址>/admin（CROSSDESK_TLS=1 时为 https://<EXTERNAL_IP>:<端口>/admin），两项都留空则关闭 ----\n";
  t += "ADMIN_USERNAME=admin\n";
  t += "ADMIN_PASSWORD=" + RandomPassword(20) + "\n\n";

  t += "# ---- TURN（Coturn）----\n";
  t += "# 信令服务与 Coturn 共享的签名密钥，切勿下发给客户端。\n";
  t += "COTURN_AUTH_SECRET=" + RandomHex(32) + "\n";
  t += "COTURN_STATELESS_NONCE_SECRET=" + RandomHex(32) + "\n";
  t += "COTURN_PORT=3478\n";
  t += "MIN_PORT=50000\n";
  t += "MAX_PORT=60000\n";
  t += "COTURN_REALM=crossdesk\n";
  t += "# 向客户端公布的 TURN 域名 / IP，留空使用 EXTERNAL_IP。\n";
  t += "COTURN_PUBLIC_HOST=\n";
  t += "COTURN_CREDENTIAL_TTL_SECONDS=3600\n\n";

  t += "# ---- 可选（以下为默认值，完整说明见仓库 .env.example）----\n";
  t += "# CROSSDESK_IMAGE=crossdesk/crossdesk-server:latest\n";
  t += "# CROSSDESK_ICE_SERVERS=\n";
  t += "# CROSSDESK_LOG_RETENTION_DAYS=185\n";
  t += "# CROSSDESK_OFFLINE_RETENTION_DAYS=180\n";
  t += "# CROSSDESK_MAX_CONNECTIONS=8192\n";
  t += "# CROSSDESK_NOFILE=32768\n";
  return t;
}

void WriteNewSecretFile(const std::string& path, const std::string& content) {
  std::error_code ec;
  if (fs::exists(path, ec))
    throw std::runtime_error("refusing to overwrite existing " + path);
  const auto parent = fs::path(path).parent_path();
  if (!parent.empty()) CreateDirectory(parent);
#ifndef _WIN32
  const mode_t old_mask = umask(077);
#endif
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
#ifndef _WIN32
  umask(old_mask);
#endif
  if (!out) throw std::runtime_error("cannot write " + path);
  out << content;
  out.close();
  if (!out) throw std::runtime_error("cannot write " + path);
}

}  // namespace bootstrap
