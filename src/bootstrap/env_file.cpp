#include "env_file.h"

#include <cstdlib>
#include <fstream>
#include <iterator>
#include <map>
#include <stdexcept>

namespace bootstrap {
namespace {

std::string Trim(const std::string& value) {
  const auto begin = value.find_first_not_of(" \t\r");
  if (begin == std::string::npos) return "";
  const auto end = value.find_last_not_of(" \t\r");
  return value.substr(begin, end - begin + 1);
}

bool IsValidKey(const std::string& key) {
  if (key.empty()) return false;
  for (size_t i = 0; i < key.size(); ++i) {
    const char ch = key[i];
    const bool alpha = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                       ch == '_';
    const bool digit = ch >= '0' && ch <= '9';
    if (!alpha && !(i > 0 && digit)) return false;
  }
  return true;
}

[[noreturn]] void Fail(size_t line_number, const std::string& reason) {
  throw std::invalid_argument("config line " + std::to_string(line_number) +
                              ": " + reason);
}

std::string ParseValue(std::string raw, size_t line_number) {
  raw = Trim(raw);
  if (raw.empty()) return "";
  const char quote = raw.front();
  if (quote == '"' || quote == '\'') {
    const auto close = raw.find(quote, 1);
    if (close == std::string::npos) Fail(line_number, "unterminated quote");
    const auto rest = Trim(raw.substr(close + 1));
    if (!rest.empty() && rest.front() != '#')
      Fail(line_number, "unexpected text after quoted value");
    return raw.substr(1, close - 1);
  }
  // 与 Compose 一致：未加引号时，空白后的 # 开始行内注释。
  for (size_t i = 1; i < raw.size(); ++i) {
    if (raw[i] == '#' && (raw[i - 1] == ' ' || raw[i - 1] == '\t'))
      return Trim(raw.substr(0, i));
  }
  return raw;
}

}  // namespace

EnvEntries ParseEnvText(const std::string& text) {
  EnvEntries entries;
  size_t line_number = 0;
  size_t position = 0;
  while (position <= text.size()) {
    auto end = text.find('\n', position);
    if (end == std::string::npos) end = text.size();
    std::string line = text.substr(position, end - position);
    position = end + 1;
    ++line_number;
    if (line_number == 1 && line.rfind("\xEF\xBB\xBF", 0) == 0)
      line.erase(0, 3);  // UTF-8 BOM
    line = Trim(line);
    if (line.empty() || line.front() == '#') {
      if (end == text.size()) break;
      continue;
    }
    if (line.rfind("export ", 0) == 0) line = Trim(line.substr(7));
    const auto equals = line.find('=');
    if (equals == std::string::npos) Fail(line_number, "expected KEY=VALUE");
    const auto key = Trim(line.substr(0, equals));
    if (!IsValidKey(key)) Fail(line_number, "invalid variable name");
    entries.emplace_back(key, ParseValue(line.substr(equals + 1), line_number));
    if (end == text.size()) break;
  }
  return entries;
}

EnvEntries ReadEnvFile(const std::string& path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) throw std::runtime_error("cannot read config file: " + path);
  const std::string text((std::istreambuf_iterator<char>(file)),
                         std::istreambuf_iterator<char>());
  try {
    return ParseEnvText(text);
  } catch (const std::invalid_argument& e) {
    throw std::invalid_argument(path + ": " + e.what());
  }
}

void SetEnv(const std::string& name, const std::string& value) {
#ifdef _WIN32
  if (_putenv_s(name.c_str(), value.c_str()) != 0)
#else
  if (setenv(name.c_str(), value.c_str(), 1) != 0)
#endif
    throw std::runtime_error("failed to set environment variable " + name);
}

size_t ApplyEnvEntries(const EnvEntries& entries) {
  // 先确定哪些变量来自进程环境，避免文件内重复键被误判为“已存在”；
  // 文件内重复键以最后一次出现为准。
  std::map<std::string, std::string> pending;
  for (const auto& [name, value] : entries) {
    if (pending.count(name) || !std::getenv(name.c_str()))
      pending[name] = value;
  }
  for (const auto& [name, value] : pending) SetEnv(name, value);
  return pending.size();
}

}  // namespace bootstrap
