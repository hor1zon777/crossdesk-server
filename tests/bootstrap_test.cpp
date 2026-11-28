#include "bootstrap/cert_generator.h"
#include "bootstrap/env_file.h"
#include "bootstrap/runtime_setup.h"

#include <openssl/pem.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string>

namespace fs = std::filesystem;

namespace {

int failures = 0;

void Expect(bool condition, const std::string& message) {
  if (!condition) {
    std::cerr << "FAIL: " << message << std::endl;
    ++failures;
  }
}

std::map<std::string, std::string> ToMap(const bootstrap::EnvEntries& entries) {
  std::map<std::string, std::string> out;
  for (const auto& [key, value] : entries) out[key] = value;
  return out;
}

template <typename Fn>
bool Throws(Fn fn) {
  try {
    fn();
  } catch (const std::exception&) {
    return true;
  }
  return false;
}

std::string ReadAll(const fs::path& path) {
  std::ifstream file(path, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(file)),
                     std::istreambuf_iterator<char>());
}

void TestEnvParsing() {
  const auto values = ToMap(bootstrap::ParseEnvText(
      "\xEF\xBB\xBF# comment\n"
      "\n"
      "EXTERNAL_IP=203.0.113.10\r\n"
      "export ADMIN_USERNAME = admin \n"
      "EMPTY=\n"
      "INLINE=value # trailing comment\n"
      "HASH=abc#def\n"
      "DOUBLE=\"quoted # kept\"\n"
      "ICE='[{\"urls\":[\"stun:203.0.113.10:3478\"]}]'\n"
      "EQUALS=a=b"));
  Expect(values.at("EXTERNAL_IP") == "203.0.113.10", "plain value with CRLF");
  Expect(values.at("ADMIN_USERNAME") == "admin", "export prefix and spaces");
  Expect(values.at("EMPTY").empty(), "empty value");
  Expect(values.at("INLINE") == "value", "inline comment stripped");
  Expect(values.at("HASH") == "abc#def", "hash without space is kept");
  Expect(values.at("DOUBLE") == "quoted # kept", "double quoted value");
  Expect(values.at("ICE") == "[{\"urls\":[\"stun:203.0.113.10:3478\"]}]",
         "single quoted JSON value");
  Expect(values.at("EQUALS") == "a=b", "value may contain equals sign");

  Expect(Throws([] { bootstrap::ParseEnvText("NO_EQUALS\n"); }),
         "missing equals rejected");
  Expect(Throws([] { bootstrap::ParseEnvText("1BAD=x\n"); }),
         "invalid key rejected");
  Expect(Throws([] { bootstrap::ParseEnvText("A=\"open\n"); }),
         "unterminated quote rejected");
}

void TestApplyEnv() {
  bootstrap::SetEnv("CD_BOOTSTRAP_TEST_EXISTING", "from-env");
  bootstrap::ApplyEnvEntries({{"CD_BOOTSTRAP_TEST_EXISTING", "from-file"},
                              {"CD_BOOTSTRAP_TEST_DUP", "first"},
                              {"CD_BOOTSTRAP_TEST_DUP", "last"}});
  Expect(std::string(std::getenv("CD_BOOTSTRAP_TEST_EXISTING")) == "from-env",
         "process environment wins over file");
  Expect(std::string(std::getenv("CD_BOOTSTRAP_TEST_DUP")) == "last",
         "last duplicate key in file wins");
}

X509* LoadCert(const std::string& pem, size_t index) {
  BIO* bio = BIO_new_mem_buf(pem.data(), static_cast<int>(pem.size()));
  X509* cert = nullptr;
  for (size_t i = 0; i <= index; ++i) {
    if (cert) X509_free(cert);
    cert = PEM_read_bio_X509(bio, nullptr, nullptr, nullptr);
  }
  BIO_free(bio);
  return cert;
}

void TestCertificates(const fs::path& base) {
  const auto dir = base / "certs";
  Expect(!bootstrap::CertificatesPresent(dir.string()),
         "missing certificates detected");
  const auto files = bootstrap::GenerateCertificates("203.0.113.10", dir.string());
  Expect(bootstrap::CertificatesPresent(dir.string()),
         "generated certificates detected");
  Expect(!fs::exists(dir / "api.crossdesk.cn_root.key"),
         "root private key is not written");

  const auto bundle = ReadAll(files.bundle_cert);
  const auto root_pem = ReadAll(files.root_cert);
  X509* server = LoadCert(bundle, 0);
  X509* chained_root = LoadCert(bundle, 1);
  X509* root = LoadCert(root_pem, 0);
  Expect(server && chained_root && root, "bundle contains server and root");
  if (server && chained_root && root) {
    Expect(X509_cmp(chained_root, root) == 0, "bundle root matches root file");
    EVP_PKEY* root_key = X509_get0_pubkey(root);
    Expect(X509_verify(server, root_key) == 1, "server signed by root");
    Expect(X509_verify(root, root_key) == 1, "root is self-signed");
    Expect(X509_check_ip_asc(server, "203.0.113.10", 0) == 1,
           "server SAN covers EXTERNAL_IP");
    Expect(X509_check_ca(root) >= 1, "root is a CA");
    Expect(X509_check_ca(server) == 0, "server is not a CA");

    BIO* key_bio = BIO_new_file(files.private_key.c_str(), "r");
    EVP_PKEY* key = PEM_read_bio_PrivateKey(key_bio, nullptr, nullptr, nullptr);
    BIO_free(key_bio);
    Expect(key && X509_check_private_key(server, key) == 1,
           "private key matches server certificate");
    EVP_PKEY_free(key);
  }
  X509_free(server);
  X509_free(chained_root);
  X509_free(root);

#ifndef _WIN32
  const auto perms = fs::status(files.private_key).permissions();
  Expect((perms & (fs::perms::group_all | fs::perms::others_all)) ==
             fs::perms::none,
         "private key is owner-only");
#endif

  Expect(Throws([&] {
           bootstrap::GenerateCertificates("203.0.113.10", dir.string());
         }),
         "existing certificates are not overwritten by default");

  const auto dns = bootstrap::GenerateCertificates("crossdesk.example.com",
                                                   (base / "dns").string());
  X509* dns_server = LoadCert(ReadAll(dns.bundle_cert), 0);
  Expect(dns_server &&
             X509_check_host(dns_server, "crossdesk.example.com", 0, 0,
                             nullptr) == 1,
         "hostname becomes DNS SAN");
  X509_free(dns_server);
}

void TestPrepareRuntime(const fs::path& base) {
  const auto paths = bootstrap::ResolvePaths((base / "data").string(),
                                             (base / "log").string());
  bootstrap::SetEnv("EXTERNAL_IP", "198.51.100.7");
  const auto plain = bootstrap::PrepareRuntime(paths, false);
  Expect(!plain.generated_certificates, "TLS disabled skips certificates");
  Expect(!fs::exists(paths.certs_dir), "TLS disabled creates no certs dir");
  const auto result = bootstrap::PrepareRuntime(paths, true);
  Expect(result.generated_certificates, "first start generates certificates");
  Expect(fs::is_directory(fs::path(paths.db_path).parent_path()),
         "database directory created");
  Expect(fs::is_directory(paths.log_dir), "log directory created");
  const auto again = bootstrap::PrepareRuntime(paths, true);
  Expect(!again.generated_certificates, "existing certificates are reused");
}

void TestConfigTemplate(const fs::path& base) {
  const auto text = bootstrap::BuildConfigTemplate();
  const auto values = ToMap(bootstrap::ParseEnvText(text));
  Expect(values.count("EXTERNAL_IP") == 1, "template has EXTERNAL_IP");
  Expect(values.at("COTURN_AUTH_SECRET").size() == 64,
         "template generates auth secret");
  Expect(values.at("COTURN_STATELESS_NONCE_SECRET").size() == 64,
         "template generates nonce secret");
  Expect(values.at("COTURN_AUTH_SECRET") !=
             values.at("COTURN_STATELESS_NONCE_SECRET"),
         "template secrets differ");
  Expect(values.at("ADMIN_PASSWORD").size() == 20,
         "template generates admin password");
  Expect(bootstrap::BuildConfigTemplate() != text,
         "each template has fresh secrets");

  const auto path = (base / "crossdesk.env").string();
  bootstrap::WriteNewSecretFile(path, text);
  Expect(ReadAll(path) == text, "config file written");
  Expect(Throws([&] { bootstrap::WriteNewSecretFile(path, text); }),
         "existing config file is not overwritten");
}

}  // namespace

int main() {
  const auto base =
      fs::temp_directory_path() /
      ("crossdesk-bootstrap-test-" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(base);
  try {
    TestEnvParsing();
    TestApplyEnv();
    TestCertificates(base);
    TestPrepareRuntime(base);
    TestConfigTemplate(base);
  } catch (const std::exception& e) {
    std::cerr << "FAIL: unexpected exception: " << e.what() << std::endl;
    ++failures;
  }
  std::error_code ec;
  fs::remove_all(base, ec);

  if (failures > 0) {
    std::cerr << failures << " failure(s)" << std::endl;
    return 1;
  }
  std::cout << "bootstrap_test passed" << std::endl;
  return 0;
}
