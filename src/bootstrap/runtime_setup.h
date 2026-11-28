/*
 * 单文件部署：启动前准备（目录、证书、Coturn 日志目录）与配置模板生成。
 * 原 docker/start.sh 的职责全部收敛到这里。
 */

#ifndef CROSSDESK_BOOTSTRAP_RUNTIME_SETUP_H
#define CROSSDESK_BOOTSTRAP_RUNTIME_SETUP_H

#include <cstdint>
#include <string>
#include <vector>

namespace bootstrap {

struct RuntimePaths {
  std::string data_dir;
  std::string log_dir;
  std::string certs_dir;
  std::string db_path;
};

RuntimePaths ResolvePaths(const std::string& data_dir,
                          const std::string& log_dir);

struct PrepareResult {
  bool generated_certificates = false;
  bool prepared_coturn_log_dir = false;
};

// 创建数据 / 数据库 / 日志目录；启用 TLS 时还会创建证书目录，并在证书缺失时
// 依据 EXTERNAL_IP 生成；设置了 CROSSDESK_COTURN_LOG_OWNER（如 65534:65534）
// 时准备 Coturn 日志子目录。
PrepareResult PrepareRuntime(const RuntimePaths& paths, bool tls_enabled);

// 生成带随机密钥的配置模板（dotenv 格式）。
std::string BuildConfigTemplate();

// 将内容写入新文件（权限 0600）；文件已存在时拒绝覆盖。
void WriteNewSecretFile(const std::string& path, const std::string& content);

}  // namespace bootstrap

#endif
