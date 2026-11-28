#include "cert_generator.h"

#include <openssl/bio.h>
#include <openssl/bn.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include <asio/ip/address.hpp>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <system_error>
#include <vector>

namespace bootstrap {
namespace {

namespace fs = std::filesystem;

constexpr int kRootKeyBits = 4096;
constexpr int kServerKeyBits = 2048;
constexpr long kRootValidDays = 3650;
constexpr long kServerValidDays = 825;

struct PkeyDeleter {
  void operator()(EVP_PKEY* p) const { EVP_PKEY_free(p); }
};
struct X509Deleter {
  void operator()(X509* p) const { X509_free(p); }
};
struct BioDeleter {
  void operator()(BIO* p) const { BIO_free(p); }
};
using PkeyPtr = std::unique_ptr<EVP_PKEY, PkeyDeleter>;
using X509Ptr = std::unique_ptr<X509, X509Deleter>;
using BioPtr = std::unique_ptr<BIO, BioDeleter>;

[[noreturn]] void ThrowOpenSsl(const std::string& what) {
  std::string message = "certificate generation failed: " + what;
  const unsigned long code = ERR_get_error();
  if (code != 0) {
    char buffer[256];
    ERR_error_string_n(code, buffer, sizeof(buffer));
    message += " (";
    message += buffer;
    message += ")";
  }
  ERR_clear_error();
  throw std::runtime_error(message);
}

void Check(int ok, const char* what) {
  if (ok != 1) ThrowOpenSsl(what);
}

PkeyPtr GenerateRsaKey(int bits) {
  PkeyPtr key(EVP_RSA_gen(static_cast<unsigned int>(bits)));
  if (!key) ThrowOpenSsl("RSA key generation");
  return key;
}

void SetRandomSerial(X509* cert) {
  BIGNUM* bn = BN_new();
  if (!bn) ThrowOpenSsl("serial allocation");
  // 159 位正随机序列号，满足 RFC 5280 的 20 字节上限。
  if (BN_rand(bn, 159, BN_RAND_TOP_ANY, BN_RAND_BOTTOM_ANY) != 1 ||
      !BN_to_ASN1_INTEGER(bn, X509_get_serialNumber(cert))) {
    BN_free(bn);
    ThrowOpenSsl("serial generation");
  }
  BN_free(bn);
}

void SetSubject(X509_NAME* name, const std::string& common_name) {
  const std::pair<const char*, std::string> fields[] = {
      {"C", "CN"},          {"ST", "Zhejiang"},  {"L", "Hangzhou"},
      {"O", "CrossDesk"},   {"OU", "CrossDesk"}, {"CN", common_name}};
  for (const auto& [field, value] : fields) {
    Check(X509_NAME_add_entry_by_txt(
              name, field, MBSTRING_UTF8,
              reinterpret_cast<const unsigned char*>(value.c_str()), -1, -1, 0),
          "subject");
  }
}

void AddExtension(X509* cert, X509* issuer, int nid, const std::string& value) {
  X509V3_CTX ctx;
  X509V3_set_ctx_nodb(&ctx);
  X509V3_set_ctx(&ctx, issuer, cert, nullptr, nullptr, 0);
  X509_EXTENSION* ext =
      X509V3_EXT_conf_nid(nullptr, &ctx, nid, value.c_str());
  if (!ext) ThrowOpenSsl("extension " + value);
  const int ok = X509_add_ext(cert, ext, -1);
  X509_EXTENSION_free(ext);
  Check(ok, "add extension");
}

X509Ptr NewCertificate(EVP_PKEY* subject_key, const std::string& common_name,
                       long valid_days) {
  X509Ptr cert(X509_new());
  if (!cert) ThrowOpenSsl("certificate allocation");
  Check(X509_set_version(cert.get(), 2), "version");
  SetRandomSerial(cert.get());
  if (!X509_gmtime_adj(X509_getm_notBefore(cert.get()), 0) ||
      !X509_gmtime_adj(X509_getm_notAfter(cert.get()),
                       valid_days * 24L * 60L * 60L))
    ThrowOpenSsl("validity");
  Check(X509_set_pubkey(cert.get(), subject_key), "public key");
  SetSubject(X509_get_subject_name(cert.get()), common_name);
  return cert;
}

std::string SubjectAltName(const std::string& host) {
  std::error_code ec;
  asio::ip::make_address(host, ec);
  return (ec ? "DNS:" : "IP:") + host;
}

template <typename Writer>
std::string ToPem(Writer writer) {
  BioPtr bio(BIO_new(BIO_s_mem()));
  if (!bio) ThrowOpenSsl("BIO allocation");
  if (writer(bio.get()) != 1) ThrowOpenSsl("PEM encoding");
  char* data = nullptr;
  const long size = BIO_get_mem_data(bio.get(), &data);
  return std::string(data, static_cast<size_t>(size));
}

void WriteFile(const fs::path& path, const std::string& content, bool secret) {
  std::error_code ec;
  fs::remove(path, ec);
  {
    // 先创建空文件并收紧权限，再写入私钥内容。
    std::ofstream create(path, std::ios::binary | std::ios::trunc);
    if (!create) throw std::runtime_error("cannot write " + path.string());
  }
  if (secret) {
    fs::permissions(path, fs::perms::owner_read | fs::perms::owner_write,
                    fs::perm_options::replace, ec);
    if (ec)
      throw std::runtime_error("cannot restrict permissions of " +
                               path.string() + ": " + ec.message());
  }
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(content.data(), static_cast<std::streamsize>(content.size()));
  out.close();
  if (!out) throw std::runtime_error("cannot write " + path.string());
}

}  // namespace

bool CertificatesPresent(const std::string& certs_dir) {
  std::error_code ec;
  const fs::path dir(certs_dir);
  for (const char* name : {kCertKeyFile, kCertBundleFile}) {
    const auto path = dir / name;
    if (!fs::is_regular_file(path, ec) || fs::file_size(path, ec) == 0 || ec)
      return false;
  }
  return true;
}

GeneratedCertificates GenerateCertificates(const std::string& host,
                                           const std::string& output_dir,
                                           bool overwrite) {
  if (host.empty()) throw std::invalid_argument("certificate host is empty");
  for (const char ch : host) {
    if (ch == ',' || ch == '\n' || ch == '\r' || ch == ' ')
      throw std::invalid_argument("invalid certificate host: " + host);
  }

  const fs::path dir(output_dir);
  std::error_code ec;
  fs::create_directories(dir, ec);
  if (ec)
    throw std::runtime_error("cannot create " + dir.string() + ": " +
                             ec.message());
  const GeneratedCertificates paths{(dir / kCertRootFile).string(),
                                    (dir / kCertBundleFile).string(),
                                    (dir / kCertKeyFile).string()};
  for (const auto& path :
       {paths.root_cert, paths.bundle_cert, paths.private_key}) {
    if (!overwrite && fs::exists(path, ec))
      throw std::runtime_error("refusing to overwrite existing " + path);
  }

  // 1. 自签名根证书。
  auto root_key = GenerateRsaKey(kRootKeyBits);
  auto root = NewCertificate(root_key.get(), host, kRootValidDays);
  Check(X509_set_issuer_name(root.get(), X509_get_subject_name(root.get())),
        "root issuer");
  AddExtension(root.get(), root.get(), NID_basic_constraints,
               "critical,CA:TRUE");
  AddExtension(root.get(), root.get(), NID_key_usage,
               "critical,keyCertSign,cRLSign");
  AddExtension(root.get(), root.get(), NID_subject_key_identifier, "hash");
  AddExtension(root.get(), root.get(), NID_authority_key_identifier,
               "keyid:always");
  if (X509_sign(root.get(), root_key.get(), EVP_sha256()) <= 0)
    ThrowOpenSsl("root signature");

  // 2. 由根证书签发的服务端证书（SAN 为 host）。
  auto server_key = GenerateRsaKey(kServerKeyBits);
  auto server = NewCertificate(server_key.get(), host, kServerValidDays);
  Check(X509_set_issuer_name(server.get(), X509_get_subject_name(root.get())),
        "server issuer");
  AddExtension(server.get(), root.get(), NID_basic_constraints,
               "critical,CA:FALSE");
  AddExtension(server.get(), root.get(), NID_key_usage,
               "critical,digitalSignature,keyEncipherment");
  AddExtension(server.get(), root.get(), NID_ext_key_usage, "serverAuth");
  AddExtension(server.get(), root.get(), NID_subject_alt_name,
               SubjectAltName(host));
  AddExtension(server.get(), root.get(), NID_subject_key_identifier, "hash");
  AddExtension(server.get(), root.get(), NID_authority_key_identifier,
               "keyid:always");
  if (X509_sign(server.get(), root_key.get(), EVP_sha256()) <= 0)
    ThrowOpenSsl("server signature");

  const auto root_pem =
      ToPem([&](BIO* bio) { return PEM_write_bio_X509(bio, root.get()); });
  const auto server_pem =
      ToPem([&](BIO* bio) { return PEM_write_bio_X509(bio, server.get()); });
  const auto key_pem = ToPem([&](BIO* bio) {
    return PEM_write_bio_PrivateKey(bio, server_key.get(), nullptr, nullptr, 0,
                                    nullptr, nullptr);
  });

  // 先写临时文件再改名；证书链最后就位，避免服务端读到不完整的一套证书。
  const std::vector<std::pair<std::string, std::pair<std::string, bool>>> files =
      {{paths.private_key, {key_pem, true}},
       {paths.root_cert, {root_pem, false}},
       {paths.bundle_cert, {server_pem + root_pem, false}}};
  for (const auto& [path, content] : files)
    WriteFile(path + ".tmp", content.first, content.second);
  for (const auto& [path, content] : files) {
    fs::rename(path + ".tmp", path, ec);
    if (ec)
      throw std::runtime_error("cannot move certificate into " + path + ": " +
                               ec.message());
  }
  return paths;
}

}  // namespace bootstrap
