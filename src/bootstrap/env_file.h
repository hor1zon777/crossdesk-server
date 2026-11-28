/*
 * 单文件部署：解析 dotenv 格式的配置文件并注入进程环境变量。
 */

#ifndef CROSSDESK_BOOTSTRAP_ENV_FILE_H
#define CROSSDESK_BOOTSTRAP_ENV_FILE_H

#include <string>
#include <utility>
#include <vector>

namespace bootstrap {

using EnvEntries = std::vector<std::pair<std::string, std::string>>;

// 解析 dotenv 文本。支持：空行与 # 注释、可选的 `export ` 前缀、
// 单 / 双引号包裹的值、未加引号值末尾以 ` #` 开头的行内注释。
// 格式错误时抛出 std::invalid_argument，消息包含行号（不包含值内容）。
EnvEntries ParseEnvText(const std::string& text);

// 读取并解析文件；文件不存在或不可读时抛出 std::runtime_error。
EnvEntries ReadEnvFile(const std::string& path);

// 将条目写入进程环境。已存在的环境变量优先（与 Docker Compose / dotenv 一致），
// 返回实际写入的条目数。
size_t ApplyEnvEntries(const EnvEntries& entries);

// 跨平台设置单个环境变量（覆盖已有值）。
void SetEnv(const std::string& name, const std::string& value);

}  // namespace bootstrap

#endif
