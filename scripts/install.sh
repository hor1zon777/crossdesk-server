#!/usr/bin/env bash
# CrossDesk Server 一键安装脚本
#
# 下载单文件二进制、生成配置并注册为 systemd 服务（崩溃 / 重启后自动拉起）。
# 重复执行即为升级：保留已有配置与数据，只替换二进制并重启服务。
#
#   curl -fsSL https://github.com/hor1zon777/crossdesk-server/releases/latest/download/install.sh \
#     | sudo bash -s -- --external-ip 203.0.113.10 --with-coturn
#
# 运行 `bash install.sh --help` 查看全部参数。

set -Eeuo pipefail

REPO="${CROSSDESK_REPO:-kunkundi/crossdesk-server}"
VERSION="latest"
BASE_URL=""
# 连接不上 GitHub 时依次尝试的国内镜像（镜像前缀 + 完整 GitHub 地址）。
# 公共镜像可用性会变化，可用 --mirror 或环境变量 CROSSDESK_GITHUB_MIRRORS（空格 / 逗号分隔）覆盖。
GITHUB_MIRRORS="${CROSSDESK_GITHUB_MIRRORS:-https://ghfast.top/ https://gh-proxy.com/ https://gh-proxy.org/}"
CUSTOM_MIRRORS=""
MIRROR_MODE="auto" # auto：GitHub 不通或下载失败时用镜像；always：只用镜像；never：不用镜像
LOCAL_BINARY=""
CONFIG="/etc/crossdesk/crossdesk.env"
EXTERNAL_IP_ARG=""
INTERNAL_IP_ARG=""
PORT_ARG=""
TLS_ARG="" # 空：保持配置；1 / 0：写入 CROSSDESK_TLS
WITH_COTURN=0
OPEN_FIREWALL=0
ASSUME_YES=0
ACTION="install"

SERVICE_NAME="crossdesk-server"
SERVICE_USER="crossdesk"
BIN_PATH="/usr/local/bin/crossdesk_server"
UNIT_PATH="/etc/systemd/system/${SERVICE_NAME}.service"
COTURN_DROPIN="/etc/systemd/system/coturn.service.d/10-crossdesk-keepalive.conf"
MANAGED_MARK="# 由 CrossDesk install.sh 管理"

NEW_CONFIG=0
TLS_ENABLED=0
TMP_DIR=""

# ---------------------------------------------------------------- 输出工具

if [[ -t 1 ]]; then
  C_INFO=$'\033[1;34m' C_OK=$'\033[1;32m' C_WARN=$'\033[1;33m' C_ERR=$'\033[1;31m' C_END=$'\033[0m'
else
  C_INFO="" C_OK="" C_WARN="" C_ERR="" C_END=""
fi

info() { printf '%s==>%s %s\n' "$C_INFO" "$C_END" "$*"; }
ok() { printf '%s[完成]%s %s\n' "$C_OK" "$C_END" "$*"; }
warn() { printf '%s[警告]%s %s\n' "$C_WARN" "$C_END" "$*" >&2; }
die() {
  printf '%s[错误]%s %s\n' "$C_ERR" "$C_END" "$*" >&2
  exit 1
}
have() { command -v "$1" >/dev/null 2>&1; }

cleanup() { if [[ -n "$TMP_DIR" ]]; then rm -rf "$TMP_DIR"; fi; }
trap cleanup EXIT
trap 'die "第 ${LINENO} 行执行失败：${BASH_COMMAND}"' ERR

usage() {
  cat <<EOF
CrossDesk Server 一键安装脚本

用法: sudo bash install.sh [选项]

安装 / 升级:
  --external-ip <IP或域名>  客户端访问的公网地址（写入配置 EXTERNAL_IP）。
                            首次安装未指定时：交互模式下询问，否则自动探测
                            （访问 api.ipify.org / icanhazip.com / ipip.net 等）。
  --internal-ip <IP>        Coturn 监听的本机网卡地址，默认自动探测
  --port <端口>             信令端口（CROSSDESK_SERVER_PORT），默认 9099
  --tls                     启用内置 TLS（WSS / HTTPS，自签名证书，CROSSDESK_TLS=1）
  --no-tls                  关闭内置 TLS，以明文 WS / HTTP 监听，由反向代理负责 HTTPS
                            （默认值；配置中已有 CROSSDESK_TLS 时保持不变）
  --with-coturn             同时安装并配置 Coturn（TURN 中继），并为其开启保活
  --open-firewall           自动在 ufw / firewalld 中放通所需端口
  --version <tag>           安装指定版本，默认 ${VERSION}
  --binary <文件>           使用本地二进制，不联网下载（离线安装）
  --mirror <URL>            只通过指定的 GitHub 镜像下载（可重复），例如
                            --mirror https://ghfast.top/
  --no-mirror               不使用镜像，只连接 GitHub
  --base-url <URL>          自定义完整下载目录（自建文件服务器），其下应有
                            crossdesk_server-linux-<架构> 与 SHA256SUMS
  --repo <owner/name>       GitHub 仓库，默认 ${REPO}
  --config <文件>           配置文件路径，默认 ${CONFIG}
  -y, --yes                 非交互模式，不询问

GitHub 镜像:
  默认先直连 GitHub；连接失败或下载中断时，依次尝试内置镜像：
    ${GITHUB_MIRRORS}
  二进制与 SHA256SUMS 会尽量从不同来源获取以交叉校验。
  GitHub 无法访问时，可同样通过镜像获取本脚本：
    curl -fsSL https://ghfast.top/https://github.com/${REPO}/releases/latest/download/install.sh | sudo bash -s -- ...

卸载:
  --uninstall               停止并移除服务和二进制，保留配置与数据
  --purge                   卸载并删除配置、数据、日志和运行用户（不可恢复）

  -h, --help                显示帮助
EOF
}

# ---------------------------------------------------------------- 参数解析

parse_args() {
  while [[ $# -gt 0 ]]; do
    case "$1" in
      --external-ip) EXTERNAL_IP_ARG="${2:?--external-ip 缺少参数}"; shift ;;
      --internal-ip) INTERNAL_IP_ARG="${2:?--internal-ip 缺少参数}"; shift ;;
      --port) PORT_ARG="${2:?--port 缺少参数}"; shift ;;
      --tls) TLS_ARG=1 ;;
      --no-tls) TLS_ARG=0 ;;
      --with-coturn) WITH_COTURN=1 ;;
      --open-firewall) OPEN_FIREWALL=1 ;;
      --version) VERSION="${2:?--version 缺少参数}"; shift ;;
      --binary) LOCAL_BINARY="${2:?--binary 缺少参数}"; shift ;;
      --base-url) BASE_URL="${2:?--base-url 缺少参数}"; shift ;;
      --mirror) CUSTOM_MIRRORS+="${2:?--mirror 缺少参数} "; MIRROR_MODE="always"; shift ;;
      --no-mirror) MIRROR_MODE="never" ;;
      --repo) REPO="${2:?--repo 缺少参数}"; shift ;;
      --config) CONFIG="${2:?--config 缺少参数}"; shift ;;
      -y | --yes) ASSUME_YES=1 ;;
      --uninstall) ACTION="uninstall" ;;
      --purge) ACTION="purge" ;;
      -h | --help) usage; exit 0 ;;
      *) die "未知参数: $1（使用 --help 查看用法）" ;;
    esac
    shift
  done

  [[ -z "$EXTERNAL_IP_ARG" ]] || valid_host "$EXTERNAL_IP_ARG" || die "--external-ip 格式不正确: $EXTERNAL_IP_ARG"
  [[ -z "$INTERNAL_IP_ARG" ]] || valid_ipv4 "$INTERNAL_IP_ARG" || die "--internal-ip 需要 IPv4 地址: $INTERNAL_IP_ARG"
  [[ -z "$PORT_ARG" ]] || valid_port "$PORT_ARG" || die "--port 必须是 1-65535 的整数: $PORT_ARG"
  [[ -z "$LOCAL_BINARY" || -f "$LOCAL_BINARY" ]] || die "找不到本地二进制: $LOCAL_BINARY"
  [[ -z "$CUSTOM_MIRRORS" ]] || GITHUB_MIRRORS="$CUSTOM_MIRRORS"
  GITHUB_MIRRORS="${GITHUB_MIRRORS//,/ }"
  local mirror
  for mirror in $GITHUB_MIRRORS; do
    [[ "$mirror" =~ ^https?://[^[:space:]]+$ ]] || die "镜像地址必须以 http:// 或 https:// 开头: $mirror"
  done
}

valid_ipv4() {
  local IFS=. part
  [[ "$1" =~ ^[0-9]{1,3}(\.[0-9]{1,3}){3}$ ]] || return 1
  for part in $1; do ((10#$part <= 255)) || return 1; done
}
# IP 或域名；限制字符集，同时保证写入配置时不会破坏 sed 表达式。
valid_host() { [[ "$1" =~ ^[A-Za-z0-9:]([A-Za-z0-9.:-]*[A-Za-z0-9])?$ ]]; }

# 数据 / 日志目录会被 chown -R 或 rm -rf，拒绝系统目录。
safe_dir() {
  case "${1%/}" in
    "" | /bin | /boot | /dev | /etc | /home | /lib | /lib64 | /opt | /proc | /root | /run | /sbin | /srv | /sys | /tmp | /usr | /usr/* | /var | /var/lib | /var/log) return 1 ;;
  esac
  [[ "$1" == /* ]]
}
valid_port() { [[ "$1" =~ ^[0-9]{1,5}$ ]] && ((10#$1 >= 1 && 10#$1 <= 65535)); }

# ---------------------------------------------------------------- 交互

can_prompt() { [[ $ASSUME_YES -eq 0 ]] && { : </dev/tty; } 2>/dev/null; }

# prompt <提示> <默认值>：输出用户输入，回车取默认值。
prompt() {
  local answer=""
  read -r -p "$1 [$2]: " answer </dev/tty || true
  printf '%s' "${answer:-$2}"
}

confirm() {
  can_prompt || return 0
  local answer=""
  read -r -p "$1 [y/N]: " answer </dev/tty || true
  [[ "$answer" =~ ^[Yy]$ ]]
}

# ---------------------------------------------------------------- 配置读写

get_conf() {
  local value=""
  [[ -f "$CONFIG" ]] || return 0
  value="$(sed -n "s/^${1}=//p" "$CONFIG" | tail -n 1)"
  value="${value%\"}" value="${value#\"}" value="${value%\'}" value="${value#\'}"
  printf '%s' "$value"
}

# 调用方保证 value 已通过 valid_* 校验（不含 | 与换行）。
set_conf() {
  local key="$1" value="$2"
  if grep -q "^${key}=" "$CONFIG"; then
    sed -i "s|^${key}=.*|${key}=${value}|" "$CONFIG"
  else
    printf '%s=%s\n' "$key" "$value" >>"$CONFIG"
  fi
}

conf_or() {
  local value
  value="$(get_conf "$1")"
  printf '%s' "${value:-$2}"
}

# ---------------------------------------------------------------- 环境检查

require_root() {
  [[ $EUID -eq 0 ]] || die "请使用 root 运行，例如：sudo bash install.sh ...（管道方式：curl ... | sudo bash -s -- ...）"
}

check_platform() {
  [[ "$(uname -s)" == "Linux" ]] || die "仅支持 Linux"
  if ! have systemctl || [[ ! -d /run/systemd/system ]]; then
    die "未检测到 systemd，无法注册系统服务"
  fi
  case "$(uname -m)" in
    x86_64 | amd64) ARCH="amd64" ;;
    aarch64 | arm64) ARCH="arm64" ;;
    *) die "不支持的架构: $(uname -m)（仅支持 amd64 / arm64）" ;;
  esac
  ASSET="crossdesk_server-linux-${ARCH}"
}

# 下载速度低于 1 KB/s 持续 20 秒即判定失败，以便尽快切换到下一个来源。
fetch() {
  if have curl; then
    curl -fL --retry 2 --connect-timeout 10 --speed-limit 1024 --speed-time 20 -sS -o "$2" "$1"
  elif have wget; then
    wget -q --tries=2 --timeout=20 -O "$2" "$1"
  else
    die "需要 curl 或 wget"
  fi
}

github_reachable() {
  if have curl; then
    curl -fsS -o /dev/null --connect-timeout 5 --max-time 10 https://github.com 2>/dev/null
  else
    wget -q --spider --tries=1 --timeout=8 https://github.com 2>/dev/null
  fi
}

github_release_url() {
  if [[ "$VERSION" == "latest" ]]; then
    printf 'https://github.com/%s/releases/latest/download/%s' "$REPO" "$1"
  else
    printf 'https://github.com/%s/releases/download/%s/%s' "$REPO" "$VERSION" "$1"
  fi
}

# 下载来源：base（--base-url）、direct（直连 GitHub）或镜像前缀。
source_url() {
  case "$1" in
    base) printf '%s/%s' "${BASE_URL%/}" "$2" ;;
    direct) github_release_url "$2" ;;
    *) printf '%s/%s' "${1%/}" "$(github_release_url "$2")" ;;
  esac
}

source_label() {
  case "$1" in
    base) printf '%s' "$BASE_URL" ;;
    direct) printf 'GitHub' ;;
    *) printf '镜像 %s' "$1" ;;
  esac
}

is_mirror() { [[ "$1" != base && "$1" != direct ]]; }

build_sources() {
  SOURCES=()
  if [[ -n "$BASE_URL" ]]; then
    SOURCES=(base)
    return
  fi
  if [[ "$MIRROR_MODE" != always ]]; then
    if [[ "$MIRROR_MODE" == never ]] || github_reachable; then
      SOURCES+=(direct)
    else
      warn "无法连接 GitHub，改用国内镜像下载"
    fi
  fi
  if [[ "$MIRROR_MODE" != never ]]; then
    local mirror
    for mirror in $GITHUB_MIRRORS; do SOURCES+=("$mirror"); done
  fi
  [[ ${#SOURCES[@]} -gt 0 ]] || die "没有可用的下载来源"
}

# fetch_from <来源> <文件名> <输出>
fetch_from() {
  if fetch "$(source_url "$1" "$2")" "$3" 2>/dev/null && [[ -s "$3" ]]; then
    return 0
  fi
  rm -f "$3"
  return 1
}

# fetch_release_file <文件名> <输出> [跳过的来源]：依次尝试各来源，成功来源写入 FETCHED_FROM。
fetch_release_file() {
  local name="$1" out="$2" skip="${3:-}" src
  for src in "${SOURCES[@]}"; do
    [[ "$src" != "$skip" ]] || continue
    if fetch_from "$src" "$name" "$out"; then
      FETCHED_FROM="$src"
      return 0
    fi
    [[ "$name" == SHA256SUMS ]] || warn "从 $(source_label "$src") 下载失败，尝试下一个来源"
  done
  return 1
}

# ---------------------------------------------------------------- 安装步骤

obtain_binary() {
  TMP_DIR="$(mktemp -d)"
  NEW_BINARY="$TMP_DIR/crossdesk_server"
  if [[ -n "$LOCAL_BINARY" ]]; then
    info "使用本地二进制: $LOCAL_BINARY"
    cp "$LOCAL_BINARY" "$NEW_BINARY"
  else
    build_sources
    info "下载 ${ASSET}（${VERSION}）..."
    fetch_release_file "$ASSET" "$NEW_BINARY" ||
      die "所有下载来源均失败。可使用 --mirror 指定其他镜像、--base-url 指定自建地址，或 --binary 离线安装"
    local bin_src="$FETCHED_FROM" sums="$TMP_DIR/SHA256SUMS" sums_src=""
    ok "已从 $(source_label "$bin_src") 下载"

    # 校验文件优先取自与二进制不同的来源，避免单个镜像同时篡改两者。
    if fetch_release_file SHA256SUMS "$sums" "$bin_src"; then
      sums_src="$FETCHED_FROM"
    elif fetch_from "$bin_src" SHA256SUMS "$sums"; then
      sums_src="$bin_src"
      ! is_mirror "$bin_src" || warn "SHA256SUMS 与二进制来自同一镜像，只能发现传输损坏，无法排除镜像篡改"
    fi
    if [[ -n "$sums_src" ]]; then
      local expected actual
      expected="$(awk -v f="$ASSET" '$2 == f || $2 == "*"f {print $1}' "$sums")"
      actual="$(sha256sum "$NEW_BINARY" | awk '{print $1}')"
      [[ -n "$expected" ]] || die "SHA256SUMS 中没有 $ASSET"
      [[ "$expected" == "$actual" ]] || die "SHA256 校验失败，文件可能损坏或被篡改"
      ok "SHA256 校验通过（校验文件来自 $(source_label "$sums_src")）"
    elif is_mirror "$bin_src"; then
      warn "未能获取 SHA256SUMS，无法校验镜像下载的二进制"
      confirm "仍要继续安装未经校验的二进制吗？" || die "已取消"
    else
      warn "该版本未提供 SHA256SUMS，跳过完整性校验"
    fi
  fi
  chmod 755 "$NEW_BINARY"
  NEW_VERSION="$("$NEW_BINARY" --version 2>&1)" ||
    die "二进制无法运行：${NEW_VERSION}（glibc 过旧时请升级到 Ubuntu 22.04 / Debian 12 或更新版本）"
}

install_binary() {
  if [[ -x "$BIN_PATH" ]]; then
    OLD_VERSION="$("$BIN_PATH" --version 2>/dev/null || echo unknown)"
    cp -p "$BIN_PATH" "${BIN_PATH}.bak"
    info "升级 ${OLD_VERSION} -> ${NEW_VERSION}（旧版本备份为 ${BIN_PATH}.bak）"
  else
    OLD_VERSION=""
    info "安装 CrossDesk Server ${NEW_VERSION}"
  fi
  # 先写临时文件再改名，运行中的旧进程不受影响（避免 Text file busy）。
  install -m 755 "$NEW_BINARY" "${BIN_PATH}.new"
  mv -f "${BIN_PATH}.new" "$BIN_PATH"
  ok "二进制已安装到 $BIN_PATH"
}

ensure_user() {
  id -u "$SERVICE_USER" >/dev/null 2>&1 && return 0
  local shell=/bin/false
  have nologin && shell="$(command -v nologin)"
  useradd --system --no-create-home --home-dir /var/lib/crossdesk --shell "$shell" "$SERVICE_USER"
  ok "已创建运行用户 $SERVICE_USER"
}

detect_public_ip() {
  local url ip
  have curl || return 0
  for url in https://api.ipify.org https://ipv4.icanhazip.com https://myip.ipip.net/s https://ifconfig.me/ip; do
    ip="$(curl -4 -fsS --max-time 5 "$url" 2>/dev/null | tr -d '[:space:]')" || continue
    valid_ipv4 "$ip" && { printf '%s' "$ip"; return 0; }
  done
}

detect_internal_ip() {
  have ip || return 0
  ip -4 route get 1.1.1.1 2>/dev/null | awk '{for (i = 1; i < NF; i++) if ($i == "src") {print $(i + 1); exit}}'
}

ensure_config() {
  install -d -m 755 "$(dirname "$CONFIG")"
  if [[ ! -f "$CONFIG" ]]; then
    local output
    output="$("$BIN_PATH" --init-config "$CONFIG" 2>&1)" || die "生成配置失败: $output"
    NEW_CONFIG=1
    ok "已生成配置 $CONFIG（含随机 TURN 密钥与管理员密码）"
  else
    info "保留已有配置 $CONFIG"
  fi

  # 公网地址：仅在指定参数或配置为空时写入。
  local current external=""
  current="$(get_conf EXTERNAL_IP)"
  if [[ -n "$EXTERNAL_IP_ARG" ]]; then
    external="$EXTERNAL_IP_ARG"
    if [[ -n "$current" && "$current" != "$external" ]]; then
      warn "EXTERNAL_IP 由 $current 改为 $external；已有证书不会自动重新生成，请参考教程轮换证书"
    fi
  elif [[ -z "$current" ]]; then
    local detected
    detected="$(detect_public_ip)"
    if can_prompt; then
      while :; do
        external="$(prompt "请输入客户端访问的公网 IP 或域名" "$detected")"
        valid_host "$external" && break
        warn "格式不正确，请重新输入"
      done
    else
      [[ -n "$detected" ]] || die "无法自动探测公网 IP，请使用 --external-ip 指定"
      external="$detected"
      info "自动探测到公网 IP: $external（不正确时使用 --external-ip 重新执行）"
    fi
  fi
  [[ -z "$external" ]] || set_conf EXTERNAL_IP "$external"

  # 内网地址
  if [[ -n "$INTERNAL_IP_ARG" ]]; then
    set_conf INTERNAL_IP "$INTERNAL_IP_ARG"
  elif [[ -z "$(get_conf INTERNAL_IP)" ]]; then
    local internal
    internal="$(detect_internal_ip)"
    [[ -z "$internal" ]] || set_conf INTERNAL_IP "$internal"
  fi

  [[ -z "$PORT_ARG" ]] || set_conf CROSSDESK_SERVER_PORT "$PORT_ARG"
  [[ -n "$(get_conf CROSSDESK_SERVER_PORT)" ]] || set_conf CROSSDESK_SERVER_PORT 9099

  # 内置 TLS：默认关闭。旧版本始终启用 TLS，升级缺少该项的旧配置时同样写入 0 并提示。
  if [[ -n "$TLS_ARG" ]]; then
    set_conf CROSSDESK_TLS "$TLS_ARG"
  elif ! grep -q "^CROSSDESK_TLS=" "$CONFIG"; then
    set_conf CROSSDESK_TLS 0
    [[ $NEW_CONFIG -eq 1 ]] || warn "内置 TLS 现已默认关闭（CROSSDESK_TLS=0），信令改为明文 WS / HTTP，请用反向代理提供 HTTPS；需继续使用内置 TLS 请加 --tls 重新执行"
  fi

  chown "root:$SERVICE_USER" "$CONFIG"
  chmod 640 "$CONFIG"

  PORT="$(get_conf CROSSDESK_SERVER_PORT)"
  valid_port "$PORT" || die "配置中的 CROSSDESK_SERVER_PORT 无效: $PORT"
  case "$(get_conf CROSSDESK_TLS)" in
    1 | true | yes | on) TLS_ENABLED=1 ;;
    *) TLS_ENABLED=0 ;;
  esac
  DATA_DIR="$(conf_or CROSSDESK_DATA_DIR /var/lib/crossdesk)"
  LOG_DIR="$(conf_or CROSSDESK_LOG_DIR /var/log/crossdesk)"
  safe_dir "$DATA_DIR" || die "CROSSDESK_DATA_DIR 必须是专用的绝对路径: $DATA_DIR"
  safe_dir "$LOG_DIR" || die "CROSSDESK_LOG_DIR 必须是专用的绝对路径: $LOG_DIR"
}

ensure_dirs() {
  local dir
  for dir in "$DATA_DIR" "$LOG_DIR"; do
    if [[ -d "$dir" && "$(stat -c %U "$dir")" != "$SERVICE_USER" ]]; then
      # 从 Docker 部署迁移时目录属于 root，一次性交给运行用户。
      chown -R "$SERVICE_USER:$SERVICE_USER" "$dir"
      info "已将 $dir 的所有者改为 $SERVICE_USER"
    fi
    install -d -m 750 -o "$SERVICE_USER" -g "$SERVICE_USER" "$dir"
  done
}

write_unit() {
  cat >"$UNIT_PATH" <<EOF
$MANAGED_MARK，重新执行脚本会覆盖本文件。
[Unit]
Description=CrossDesk Server
Documentation=https://github.com/${REPO}
After=network-online.target
Wants=network-online.target
# 保活：不限制重启次数
StartLimitIntervalSec=0

[Service]
Type=simple
User=${SERVICE_USER}
Group=${SERVICE_USER}
ExecStart=${BIN_PATH} --config ${CONFIG}
Restart=always
RestartSec=3
TimeoutStopSec=20
LimitNOFILE=32768

# 安全加固：只允许写入数据和日志目录
NoNewPrivileges=true
ProtectSystem=strict
ProtectHome=true
PrivateTmp=true
ReadWritePaths=${DATA_DIR} ${LOG_DIR}

[Install]
WantedBy=multi-user.target
EOF
  systemctl daemon-reload
  ok "已注册 systemd 服务 ${SERVICE_NAME}（开机自启，异常退出 3 秒后自动重启）"
}

port_listening() {
  have ss || return 0
  ss -Hltn "sport = :$1" 2>/dev/null | grep -q .
}

check_port_free() {
  systemctl is-active --quiet "$SERVICE_NAME" && return 0
  if have ss && port_listening "$PORT"; then
    die "端口 $PORT 已被占用（$(ss -Hltnp "sport = :$PORT" 2>/dev/null | head -n 1)）。如为旧的 Docker 部署，请先执行 docker compose down；或使用 --port 更换端口"
  fi
}

start_service() {
  systemctl enable "$SERVICE_NAME" >/dev/null 2>&1
  if systemctl is-active --quiet "$SERVICE_NAME"; then
    systemctl restart "$SERVICE_NAME"
  else
    systemctl start "$SERVICE_NAME"
  fi
  info "等待服务启动（首次启动需生成证书，可能需要数秒）..."
  for _ in $(seq 1 60); do
    if systemctl is-active --quiet "$SERVICE_NAME" && port_listening "$PORT"; then
      ok "服务已启动，监听端口 $PORT"
      return 0
    fi
    sleep 1
  done
  journalctl -u "$SERVICE_NAME" -n 30 --no-pager >&2 || true
  die "服务未能在 60 秒内启动，请根据上方日志排查（sudo journalctl -u ${SERVICE_NAME}）"
}

# ---------------------------------------------------------------- Coturn

setup_coturn() {
  info "安装并配置 Coturn..."
  if ! have turnserver; then
    if have apt-get; then
      DEBIAN_FRONTEND=noninteractive apt-get update -qq
      DEBIAN_FRONTEND=noninteractive apt-get install -y -qq coturn >/dev/null
    elif have dnf; then
      dnf install -y -q coturn || die "安装 coturn 失败（RHEL 系需要先启用 EPEL）"
    elif have yum; then
      yum install -y -q coturn || die "安装 coturn 失败（RHEL 系需要先启用 EPEL）"
    else
      die "无法识别包管理器，请手动安装 coturn 后重新执行"
    fi
  fi

  local conf=/etc/turnserver.conf group="" internal external turn_port min_port max_port
  if [[ -d /etc/coturn ]]; then conf=/etc/coturn/turnserver.conf; fi
  local candidate
  for candidate in turnserver coturn; do
    if getent group "$candidate" >/dev/null; then
      group="$candidate"
      break
    fi
  done

  internal="$(get_conf INTERNAL_IP)"
  [[ -n "$internal" ]] || die "配置中 INTERNAL_IP 为空，请使用 --internal-ip 指定"
  external="$(get_conf EXTERNAL_IP)"
  if ! valid_ipv4 "$external"; then
    # Coturn 的 external-ip 只接受 IP，域名时解析为 IPv4。
    external="$(getent ahostsv4 "$external" 2>/dev/null | awk 'NR == 1 {print $1}')"
    valid_ipv4 "$external" || die "无法将 EXTERNAL_IP 解析为 IPv4，Coturn 需要公网 IP"
  fi
  turn_port="$(conf_or COTURN_PORT 3478)"
  min_port="$(conf_or MIN_PORT 50000)"
  max_port="$(conf_or MAX_PORT 60000)"
  local secret realm
  secret="$(get_conf COTURN_AUTH_SECRET)"
  realm="$(conf_or COTURN_REALM crossdesk)"
  [[ -n "$secret" ]] || die "配置中 COTURN_AUTH_SECRET 为空"

  if [[ -f "$conf" ]] && ! head -n 1 "$conf" | grep -qF "$MANAGED_MARK"; then
    cp -p "$conf" "${conf}.bak.$(date +%Y%m%d%H%M%S)"
    info "已备份原 Coturn 配置"
  fi
  (
    umask 077
    cat >"$conf" <<EOF
$MANAGED_MARK，内容来自 ${CONFIG}，重新执行脚本会覆盖本文件。
listening-port=${turn_port}
listening-ip=${internal}
relay-ip=${internal}
external-ip=${external}/${internal}
min-port=${min_port}
max-port=${max_port}
fingerprint
use-auth-secret
static-auth-secret=${secret}
realm=${realm}
no-tls
no-dtls
no-cli
no-multicast-peers
syslog
EOF
  )
  [[ -z "$group" ]] || { chown "root:$group" "$conf"; chmod 640 "$conf"; }

  # 旧版 Debian / Ubuntu 软件包需要显式启用。
  [[ ! -f /etc/default/coturn ]] || sed -i 's/^#\s*TURNSERVER_ENABLED=1/TURNSERVER_ENABLED=1/' /etc/default/coturn

  mkdir -p "$(dirname "$COTURN_DROPIN")"
  cat >"$COTURN_DROPIN" <<EOF
$MANAGED_MARK：Coturn 保活
[Unit]
StartLimitIntervalSec=0

[Service]
Restart=always
RestartSec=3
EOF
  systemctl daemon-reload
  systemctl enable coturn >/dev/null 2>&1
  systemctl restart coturn
  sleep 2
  systemctl is-active --quiet coturn ||
    { journalctl -u coturn -n 20 --no-pager >&2 || true; die "Coturn 启动失败"; }
  ok "Coturn 已启动（${conf}，异常退出自动重启）"
}

# ---------------------------------------------------------------- 防火墙

firewall_rules() {
  # 输出 "端口 协议" 列表；关闭内置 TLS 时信令端口只应由反向代理访问，不对外放通。
  [[ $TLS_ENABLED -eq 0 ]] || printf '%s tcp\n' "$PORT"
  local turn_port min_port max_port
  turn_port="$(conf_or COTURN_PORT 3478)"
  min_port="$(conf_or MIN_PORT 50000)"
  max_port="$(conf_or MAX_PORT 60000)"
  printf '%s tcp\n%s udp\n%s-%s udp\n' "$turn_port" "$turn_port" "$min_port" "$max_port"
}

open_firewall() {
  local port proto
  if have ufw && ufw status 2>/dev/null | grep -q "Status: active"; then
    while read -r port proto; do ufw allow "${port/-/:}/${proto}" >/dev/null; done < <(firewall_rules)
    ok "已在 ufw 中放通端口"
  elif have firewall-cmd && firewall-cmd --state >/dev/null 2>&1; then
    while read -r port proto; do firewall-cmd --permanent --add-port="${port}/${proto}" >/dev/null; done < <(firewall_rules)
    firewall-cmd --reload >/dev/null
    ok "已在 firewalld 中放通端口"
  else
    info "未检测到启用中的 ufw / firewalld，跳过本机防火墙配置"
  fi
}

# ---------------------------------------------------------------- 汇总

print_summary() {
  local external admin_user admin_pass
  external="$(get_conf EXTERNAL_IP)"
  admin_user="$(get_conf ADMIN_USERNAME)"
  admin_pass="$(get_conf ADMIN_PASSWORD)"
  printf '\n%s==================== 安装完成 ====================%s\n' "$C_OK" "$C_END"
  printf '版本:       %s\n' "$NEW_VERSION"
  if [[ $TLS_ENABLED -eq 1 ]]; then
    printf '信令地址:   wss://%s:%s\n' "$external" "$PORT"
  else
    printf '信令地址:   ws://127.0.0.1:%s（内置 TLS 已关闭，请用反向代理对外提供 wss / https）\n' "$PORT"
  fi
  printf '配置文件:   %s\n' "$CONFIG"
  [[ $TLS_ENABLED -eq 0 ]] || printf '根证书:     %s/certs/api.crossdesk.cn_root.crt（导入到每台客户端）\n' "$DATA_DIR"
  if [[ -n "$admin_user" && -n "$admin_pass" ]]; then
    if [[ $TLS_ENABLED -eq 1 ]]; then
      printf '管理后台:   https://%s:%s/admin\n' "$external" "$PORT"
    else
      printf '管理后台:   https://<反向代理域名>/admin（内网调试可直接用 http://127.0.0.1:%s/admin）\n' "$PORT"
    fi
    if [[ $NEW_CONFIG -eq 1 ]]; then
      printf '管理员:     %s / %s（请妥善保存）\n' "$admin_user" "$admin_pass"
    else
      printf '管理员:     %s（密码见配置文件 ADMIN_PASSWORD）\n' "$admin_user"
    fi
  fi
  printf '\n常用命令:\n'
  printf '  查看状态   systemctl status %s\n' "$SERVICE_NAME"
  printf '  查看日志   journalctl -u %s -f\n' "$SERVICE_NAME"
  printf '  修改配置后 systemctl restart %s\n' "$SERVICE_NAME"
  printf '  升级       重新执行本脚本\n'
  printf '  卸载       bash install.sh --uninstall\n'

  printf '\n请确认云服务商安全组已放通:\n'
  local port proto
  while read -r port proto; do printf '  %-12s %s\n' "$port" "$proto"; done < <(firewall_rules)
  [[ $TLS_ENABLED -eq 1 ]] || printf '  %-12s %s\n' "443" "tcp（反向代理，自行配置）"
  if [[ $WITH_COTURN -eq 0 ]] && ! systemctl is-active --quiet coturn 2>/dev/null; then
    printf '\n%s提示:%s 未安装 TURN 中继，无法 P2P 直连的客户端将连接失败。\n' "$C_WARN" "$C_END"
    printf '      重新执行并加上 --with-coturn 即可自动安装 Coturn。\n'
  fi
  printf '\n客户端配置与证书导入见: https://github.com/%s/blob/HEAD/docs/BINARY_DEPLOYMENT.md#clients\n' "$REPO"
}

# ---------------------------------------------------------------- 卸载

uninstall() {
  local data_dir log_dir
  data_dir="$(conf_or CROSSDESK_DATA_DIR /var/lib/crossdesk)"
  log_dir="$(conf_or CROSSDESK_LOG_DIR /var/log/crossdesk)"

  if [[ "$ACTION" == "purge" ]]; then
    if ! safe_dir "$data_dir" || ! safe_dir "$log_dir"; then
      die "数据或日志目录不是专用路径，拒绝删除: $data_dir $log_dir"
    fi
    printf '将删除：%s、%s、%s 以及用户 %s\n' "$CONFIG" "$data_dir" "$log_dir" "$SERVICE_USER"
    confirm "确认删除所有数据？此操作不可恢复" || die "已取消"
  fi

  info "停止并移除服务..."
  systemctl disable --now "$SERVICE_NAME" >/dev/null 2>&1 || true
  rm -f "$UNIT_PATH" "$BIN_PATH" "${BIN_PATH}.bak"
  if [[ -f "$COTURN_DROPIN" ]]; then
    rm -f "$COTURN_DROPIN"
    rmdir "$(dirname "$COTURN_DROPIN")" 2>/dev/null || true
    info "已移除 Coturn 保活配置；Coturn 软件包本身未卸载（apt-get remove coturn）"
  fi
  systemctl daemon-reload

  if [[ "$ACTION" == "purge" ]]; then
    rm -f "$CONFIG"
    rmdir "$(dirname "$CONFIG")" 2>/dev/null || true
    rm -rf "$data_dir" "$log_dir"
    userdel "$SERVICE_USER" 2>/dev/null || true
    ok "已卸载并删除全部数据"
  else
    ok "已卸载。配置 ${CONFIG} 与数据 ${data_dir} 已保留，使用 --purge 可彻底删除"
  fi
}

# ---------------------------------------------------------------- 主流程

main() {
  parse_args "$@"
  require_root
  if [[ "$ACTION" != "install" ]]; then
    uninstall
    return
  fi
  check_platform
  obtain_binary
  install_binary
  ensure_user
  ensure_config
  ensure_dirs
  write_unit
  check_port_free
  start_service
  [[ $WITH_COTURN -eq 0 ]] || setup_coturn
  [[ $OPEN_FIREWALL -eq 0 ]] || open_firewall
  print_summary
}

# 测试时可设置 CROSSDESK_INSTALL_SOURCED=1 只加载函数。
[[ "${CROSSDESK_INSTALL_SOURCED:-0}" == 1 ]] || main "$@"
