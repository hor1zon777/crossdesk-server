/*
 * 单文件部署：使用内置 OpenSSL 生成自签名根证书与服务端证书，
 * 替代原 docker/generate_certs.sh，运行环境无需安装 openssl 命令。
 */

#ifndef CROSSDESK_BOOTSTRAP_CERT_GENERATOR_H
#define CROSSDESK_BOOTSTRAP_CERT_GENERATOR_H

#include <string>

namespace bootstrap {

// 程序约定的证书文件名（与 Coturn 挂载路径保持一致）。
constexpr char kCertRootFile[] = "api.crossdesk.cn_root.crt";
constexpr char kCertBundleFile[] = "api.crossdesk.cn_bundle.crt";
constexpr char kCertKeyFile[] = "api.crossdesk.cn.key";

struct GeneratedCertificates {
  std::string root_cert;
  std::string bundle_cert;
  std::string private_key;
};

// 在 output_dir 中为 host（IP 或域名）生成一套证书：
//   - 根证书（RSA 4096，10 年），仅输出证书，根私钥不落盘；
//   - 服务端私钥（RSA 2048，权限 0600）；
//   - 服务端证书链 bundle（服务端证书 + 根证书，825 天）。
// overwrite 为 false 时，任一目标文件已存在即拒绝覆盖。
// 失败时抛出 std::runtime_error。
GeneratedCertificates GenerateCertificates(const std::string& host,
                                           const std::string& output_dir,
                                           bool overwrite = false);

// 服务端私钥与证书链都存在且非空时返回 true。
bool CertificatesPresent(const std::string& certs_dir);

}  // namespace bootstrap

#endif
