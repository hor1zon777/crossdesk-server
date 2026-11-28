/*
 * @Author: DI JUNKUN
 * @Date: 2025-09-08
 * Copyright (c) 2025 by DI JUNKUN, All Rights Reserved.
 */

#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include "bootstrap/cert_generator.h"
#include "bootstrap/env_file.h"
#include "bootstrap/runtime_setup.h"
#include "log/log.h"
#include "signal_server.h"

#ifndef CROSSDESK_SERVER_VERSION
#define CROSSDESK_SERVER_VERSION "dev"
#endif

namespace {

constexpr char kDefaultPort[] = "9090";
constexpr char kDefaultDataDir[] = "/var/lib/crossdesk";
constexpr char kDefaultLogDir[] = "/var/log/crossdesk";
constexpr char kDefaultConfigFile[] = "crossdesk.env";

// 日志初始化前的错误只输出到 stderr，避免在当前目录意外创建日志目录。
bool g_logger_ready = false;

uint16_t ParsePort(const std::string& port) {
  size_t parsed_len = 0;
  int value = 0;

  try {
    value = std::stoi(port, &parsed_len);
  } catch (const std::exception&) {
    throw std::invalid_argument("Invalid port: " + port);
  }

  if (parsed_len != port.size() || value < 1 || value > 65535) {
    throw std::out_of_range("Port must be an integer in range 1-65535: " +
                            port);
  }

  return static_cast<uint16_t>(value);
}

std::string Env(const char* name) {
  const char* raw = std::getenv(name);
  return raw ? raw : "";
}

// CROSSDESK_TLS：1 / true / yes / on 开启，0 / false / no / off / 空 关闭（默认）。
bool ParseTlsFlag(std::string value) {
  for (auto& ch : value)
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  if (value.empty() || value == "0" || value == "false" || value == "no" ||
      value == "off")
    return false;
  if (value == "1" || value == "true" || value == "yes" || value == "on")
    return true;
  throw std::invalid_argument("CROSSDESK_TLS must be 0 or 1: " + value);
}

void PrintUsage(const char* program) {
  std::cout
      << "CrossDesk Server " << CROSSDESK_SERVER_VERSION << "\n\n"
      << "用法:\n"
      << "  " << program << " [选项] [端口]\n"
      << "  " << program << " --init-config [文件]\n"
      << "  " << program << " --generate-certs <IP或域名> <目录>\n\n"
      << "选项:\n"
      << "  -c, --config <文件>   加载 dotenv 格式配置；默认读取当前目录的 "
      << kDefaultConfigFile << "（存在时）\n"
      << "  -p, --port <端口>     信令 / 管理后台端口（默认 CROSSDESK_SERVER_PORT 或 "
      << kDefaultPort << "）\n"
      << "      --data-dir <目录> 数据库与证书目录（默认 CROSSDESK_DATA_DIR 或 "
      << kDefaultDataDir << "）\n"
      << "      --log-dir <目录>  日志目录（默认 CROSSDESK_LOG_DIR 或 "
      << kDefaultLogDir << "）\n"
      << "      --init-config     生成带随机密钥的配置模板，写入文件或标准输出\n"
      << "      --generate-certs  在指定目录生成一套新证书（用于轮换），不覆盖已有文件\n"
      << "  -v, --version         显示版本\n"
      << "  -h, --help            显示帮助\n\n"
      << "默认以明文 WS / HTTP 监听，由前置反向代理负责 HTTPS；\n"
      << "设置 CROSSDESK_TLS=1 后改为 WSS / HTTPS，首次启动按 EXTERNAL_IP 生成自签名证书。\n";
}

struct Options {
  std::string config_path;
  bool config_explicit = false;
  std::string port;
  std::string data_dir;
  std::string log_dir;
};

[[noreturn]] void UsageError(const std::string& message) {
  throw std::invalid_argument(message + "（使用 --help 查看用法）");
}

int RunInitConfig(const std::vector<std::string>& args) {
  if (args.size() > 1) UsageError("--init-config 最多接受一个文件参数");
  const auto content = bootstrap::BuildConfigTemplate();
  if (args.empty() || args[0] == "-") {
    std::cout << content;
    return 0;
  }
  bootstrap::WriteNewSecretFile(args[0], content);
  std::cerr << "已生成配置文件: " << args[0] << "\n"
            << "请填写 EXTERNAL_IP 并核对 INTERNAL_IP，然后运行:\n"
            << "  crossdesk_server --config " << args[0] << "\n";
  return 0;
}

int RunGenerateCerts(const std::vector<std::string>& args) {
  if (args.size() != 2)
    UsageError("--generate-certs 需要两个参数: <IP或域名> <目录>");
  const auto files = bootstrap::GenerateCertificates(args[0], args[1]);
  std::cout << "证书已生成:\n"
            << "  客户端根证书: " << files.root_cert << "\n"
            << "  服务端证书链: " << files.bundle_cert << "\n"
            << "  服务端私钥:   " << files.private_key << "\n";
  return 0;
}

Options ParseOptions(int argc, char* argv[]) {
  Options options;
  auto value_of = [&](int* i, const std::string& flag) -> std::string {
    if (*i + 1 >= argc) UsageError(flag + " 缺少参数");
    return argv[++*i];
  };
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "-c" || arg == "--config") {
      options.config_path = value_of(&i, arg);
      options.config_explicit = true;
    } else if (arg == "-p" || arg == "--port") {
      options.port = value_of(&i, arg);
    } else if (arg == "--data-dir") {
      options.data_dir = value_of(&i, arg);
    } else if (arg == "--log-dir") {
      options.log_dir = value_of(&i, arg);
    } else if (!arg.empty() && arg[0] == '-') {
      UsageError("未知选项: " + arg);
    } else if (options.port.empty()) {
      options.port = arg;  // 兼容旧用法：crossdesk_server <端口>
    } else {
      UsageError("多余的参数: " + arg);
    }
  }
  return options;
}

// 返回实际加载的配置文件路径（未加载时为空）。
std::string LoadConfig(Options* options) {
  if (!options->config_explicit) {
    options->config_path = Env("CROSSDESK_CONFIG");
    options->config_explicit = !options->config_path.empty();
  }
  if (!options->config_explicit) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(kDefaultConfigFile, ec)) return "";
    options->config_path = kDefaultConfigFile;
  }
  bootstrap::ApplyEnvEntries(bootstrap::ReadEnvFile(options->config_path));
  return options->config_path;
}

std::string FirstNonEmpty(std::initializer_list<std::string> values) {
  for (const auto& value : values)
    if (!value.empty()) return value;
  return "";
}

int RunServer(Options options) {
  const auto config_path = LoadConfig(&options);
  const auto port = ParsePort(
      FirstNonEmpty({options.port, Env("CROSSDESK_SERVER_PORT"), kDefaultPort}));
  const auto paths = bootstrap::ResolvePaths(
      FirstNonEmpty({options.data_dir, Env("CROSSDESK_DATA_DIR"), kDefaultDataDir}),
      FirstNonEmpty({options.log_dir, Env("CROSSDESK_LOG_DIR"), kDefaultLogDir}));

  const bool tls_enabled = ParseTlsFlag(Env("CROSSDESK_TLS"));

  // 证书生成可能耗时数秒，先于日志初始化完成，失败时直接报错退出。
  const auto prepared = bootstrap::PrepareRuntime(paths, tls_enabled);

  InitLogger(paths.log_dir);
  g_logger_ready = true;
  LOG_INFO("CrossDesk Server {} starting: config={} data_dir={} log_dir={}",
           CROSSDESK_SERVER_VERSION, config_path.empty() ? "(none)" : config_path,
           paths.data_dir, paths.log_dir);
  if (prepared.generated_certificates)
    LOG_INFO("Generated self-signed certificates for EXTERNAL_IP; distribute "
             "{}/{} to clients",
             paths.certs_dir, bootstrap::kCertRootFile);
  if (prepared.prepared_coturn_log_dir)
    LOG_INFO("Prepared Coturn log directory under {}", paths.log_dir);

  SignalServer s(port, paths.certs_dir, paths.db_path, tls_enabled);
  s.Run();
  return 0;
}

}  // namespace

int main(int argc, char* argv[]) {
  std::vector<std::string> args(argv + 1, argv + argc);
  try {
    if (!args.empty()) {
      const auto& command = args[0];
      const std::vector<std::string> rest(args.begin() + 1, args.end());
      if (command == "-h" || command == "--help") {
        PrintUsage(argv[0]);
        return 0;
      }
      if (command == "-v" || command == "--version") {
        std::cout << CROSSDESK_SERVER_VERSION << std::endl;
        return 0;
      }
      if (command == "--init-config") return RunInitConfig(rest);
      if (command == "--generate-certs") return RunGenerateCerts(rest);
    }
    return RunServer(ParseOptions(argc, argv));
  } catch (std::exception& e) {
    std::cerr << "Fatal error: " << e.what() << std::endl;
    try {
      if (g_logger_ready) LOG_ERROR("Fatal error: {}", e.what());
    } catch (...) {
      // The logger itself may have failed to initialize its required file.
    }
    return 1;
  } catch (...) {
    std::cerr << "Unknown fatal error occurred" << std::endl;
    try {
      if (g_logger_ready) LOG_ERROR("Unknown fatal error occurred");
    } catch (...) {
    }
    return 1;
  }
}
