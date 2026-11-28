# 二进制部署教程

[返回项目首页](../README.md) · [部署与构建指南](DEPLOYMENT.md) · [English](BINARY_DEPLOYMENT_EN.md)

本教程从一台全新的 Linux 服务器开始，不使用 Docker，只用一个 `crossdesk_server` 可执行文件部署 CrossDesk Server，并用发行版自带的 Coturn 提供 TURN 中继。全程约 15 分钟。

[一键安装](#one-click) · [准备](#prepare) · [安装](#install) · [配置](#configure) · [试运行](#trial) · [systemd](#systemd) · [Coturn](#coturn) · [防火墙与反向代理](#firewall) · [验证](#verify) · [客户端](#clients) · [日常维护](#maintenance) · [从 Docker 迁移](#migrate) · [常见问题](#faq)

<a id="one-click"></a>

## 一键安装（推荐）

脚本 [`scripts/install.sh`](../scripts/install.sh) 会自动完成本教程第 1–6 步：下载并校验二进制、创建运行用户、生成配置、注册 systemd 服务（开机自启，异常退出 3 秒后自动重启、不限次数），并可选安装 Coturn 和放通本机防火墙。

```bash
curl -fsSL https://github.com/hor1zon777/crossdesk-server/releases/latest/download/install.sh \
  | sudo bash -s -- --external-ip 203.0.113.10 --with-coturn --open-firewall
```

把 `203.0.113.10` 换成服务器公网 IP。省略 `--external-ip` 时，脚本会在终端中询问，非交互环境下自动探测。新安装默认关闭内置 TLS（`CROSSDESK_TLS=0`），服务只监听明文 WS / HTTP，需要再配置一个 HTTPS 反向代理，见[第 6 步](#reverse-proxy)；加 `--tls` 可改用内置 TLS（自签名证书）。安装完成后会打印信令地址和管理后台账号（启用内置 TLS 时还有根证书路径），随后按[第 8 步](#clients)配置客户端，并在云服务商安全组中放通端口；关闭 TLS 时脚本提示的是反向代理使用的 `443`。

| 参数 | 说明 |
| --- | --- |
| `--external-ip <IP或域名>` | 客户端访问的公网地址 |
| `--internal-ip <IP>` | Coturn 监听的本机地址，默认自动探测 |
| `--port <端口>` | 信令端口，默认 `9099` |
| `--with-coturn` | 安装并配置 Coturn，同样开启保活 |
| `--tls` | 启用内置 TLS（WSS / HTTPS，自签名证书），写入 `CROSSDESK_TLS=1` |
| `--no-tls` | 关闭内置 TLS，写入 `CROSSDESK_TLS=0`；新安装的默认值 |
| `--open-firewall` | 在已启用的 ufw / firewalld 中放通端口；关闭 TLS 时**不会**放通信令端口（只应由反向代理访问），请自行放通反向代理的 `443` |
| `--version <tag>` | 安装指定版本 |
| `--binary <文件>` | 使用本地二进制离线安装 |
| `--mirror <URL>` | 只通过指定的 GitHub 镜像下载（可重复） |
| `--no-mirror` | 不使用镜像，只连接 GitHub |
| `--base-url <URL>` | 自定义完整下载目录（自建文件服务器） |
| `-y, --yes` | 非交互模式 |
| `--uninstall` / `--purge` | 卸载服务；`--purge` 同时删除配置、数据和运行用户 |

- **升级**：重新执行同一条命令即可，已有配置和数据会保留，旧二进制备份为 `crossdesk_server.bak`。升级前仍建议按[第 9 步](#maintenance)备份数据。旧版始终启用内置 TLS，新版默认关闭：升级时若已有配置没有 `CROSSDESK_TLS` 一项，脚本会写入 `CROSSDESK_TLS=0` 并提示，信令改为明文，请先部署好反向代理；要继续使用内置 TLS，加 `--tls` 重新执行即可。
- **校验**：Release 附带 `SHA256SUMS`，脚本下载后自动校验，不匹配时中止安装。
- **国内网络**：脚本先直连 GitHub，连接失败或下载中断（低于 1 KB/s 持续 20 秒）时，依次改用内置镜像 `ghfast.top`、`gh-proxy.com`、`gh-proxy.org`。二进制与 `SHA256SUMS` 会尽量从不同来源获取以交叉校验，单个镜像篡改文件时会被发现。如果连脚本本身都下载不了，可以通过镜像获取：

  ```bash
  curl -fsSL https://ghfast.top/https://github.com/hor1zon777/crossdesk-server/releases/latest/download/install.sh \
    | sudo bash -s -- --external-ip 203.0.113.10 --with-coturn
  ```

  公共镜像的可用性会变化；内置镜像都失效时，用 `--mirror <URL>` 指定其他镜像，或设置环境变量 `CROSSDESK_GITHUB_MIRRORS`（空格分隔）。
- **注意**：脚本会覆盖它管理的 `crossdesk-server.service`；使用 `--with-coturn` 时还会覆盖 Coturn 配置（原文件先备份为 `turnserver.conf.bak.<时间>`）。
- **更谨慎的做法**：可以先下载脚本，阅读后再执行：`curl -fsSLO .../install.sh && less install.sh && sudo bash install.sh --help`。

希望了解每一步做了什么，或需要手动部署时，继续阅读下文。

<a id="prepare"></a>

## 0. 准备工作

| 项目 | 要求 |
| --- | --- |
| 系统 | Linux **amd64 或 arm64**，glibc ≥ 2.35（Ubuntu 22.04+、Debian 12+ 等） |
| 权限 | 可以使用 `sudo` |
| 网络 | 一个客户端可以访问的公网 IP（或域名） |
| 端口 | `443/TCP`（反向代理，对外）、`3478/TCP+UDP`（STUN/TURN）、`50000–60000/UDP`（TURN 中继）；信令端口 `9099/TCP` 默认只给反向代理访问，仅 `CROSSDESK_TLS=1` 时才对外放通 |
| 域名与证书 | 默认模式需要一个解析到本机的域名，并由反向代理（nginx / Caddy 等）持有受信任证书（如 Let's Encrypt）；改用 `CROSSDESK_TLS=1` 内置 TLS 时只需公网 IP |

确认架构和 glibc 版本：

```bash
uname -m          # x86_64 对应 amd64，aarch64 对应 arm64
ldd --version | head -n 1
```

记下两个地址，后面配置要用：

- **公网 IP（`EXTERNAL_IP`）**：客户端连接的地址。云服务器可在控制台查看，或在服务器上执行 `curl -4 https://ifconfig.me`（访问外部服务）。
- **内网 IP（`INTERNAL_IP`）**：服务器网卡上的地址，用 `ip -4 addr` 查看。公网 IP 直接配置在网卡上时，两者相同。

<a id="install"></a>

## 1. 下载并安装二进制

从 [GitHub Release](https://github.com/hor1zon777/crossdesk-server/releases) 下载与架构对应的文件。下面的命令会根据 `uname -m` 自动选择最新版本：

```bash
case "$(uname -m)" in
  x86_64)  ARCH=amd64 ;;
  aarch64) ARCH=arm64 ;;
  *) echo "不支持的架构: $(uname -m)"; exit 1 ;;
esac
curl -fLo crossdesk_server \
  "https://github.com/hor1zon777/crossdesk-server/releases/latest/download/crossdesk_server-linux-${ARCH}"
sudo install -m 755 crossdesk_server /usr/local/bin/crossdesk_server
crossdesk_server --version
```

生产环境建议把 `latest` 换成固定版本，例如 `releases/download/v1.2.0/crossdesk_server-linux-amd64`，便于回滚和排查问题。

`crossdesk_server` 是自包含的单文件：管理后台页面已内嵌，（启用内置 TLS 时）证书由程序自己生成，C++ 运行库、OpenSSL 和 SQLite 都已静态链接，不需要额外安装依赖。

<a id="configure"></a>

## 2. 创建运行用户与配置

使用专用的非 root 用户运行服务。信令端口大于 1024，不需要 root 权限：

```bash
sudo useradd --system --home-dir /var/lib/crossdesk --shell /usr/sbin/nologin crossdesk
sudo install -d -o crossdesk -g crossdesk -m 750 /var/lib/crossdesk /var/log/crossdesk
sudo install -d -m 755 /etc/crossdesk
```

生成配置文件。程序会自动填入随机的 TURN 密钥和管理员密码，并探测本机地址写入 `INTERNAL_IP`：

```bash
sudo crossdesk_server --init-config /etc/crossdesk/crossdesk.env
sudo chown root:crossdesk /etc/crossdesk/crossdesk.env
sudo chmod 640 /etc/crossdesk/crossdesk.env
```

编辑配置：

```bash
sudo vi /etc/crossdesk/crossdesk.env
```

至少需要确认下面几项：

| 配置 | 怎么填 |
| --- | --- |
| `EXTERNAL_IP` | **必填**，第 0 步记下的公网 IP，用于默认的 STUN / TURN 地址。也可以填域名；`CROSSDESK_TLS=1` 时自动生成的证书会写入它 |
| `CROSSDESK_TLS` | 模板默认 `0`：服务监听明文 WS / HTTP，由[反向代理](#reverse-proxy)提供 `wss://` / `https://`，不创建 `certs` 目录。`1`：启用内置 TLS（WSS / HTTPS）并在首次启动时生成自签名证书。可填 `1/true/yes/on` 或 `0/false/no/off`（也可留空表示关闭），其他值会使启动失败 |
| `CROSSDESK_TRUSTED_PROXIES` | 可信反向代理的 IP / CIDR（逗号或空格分隔），模板默认 `127.0.0.1,::1`；代理在本机时无需修改，详见[第 6 步](#reverse-proxy) |
| `INTERNAL_IP` | 已自动探测，与 `ip -4 addr` 的结果核对 |
| `CROSSDESK_SERVER_PORT` | 信令端口，默认 `9099` |
| `ADMIN_USERNAME` / `ADMIN_PASSWORD` | 管理后台账号，密码已随机生成；两项都清空则关闭后台 |
| `COTURN_AUTH_SECRET` | 已随机生成，第 5 步配置 Coturn 时需要**原样复制** |

其他配置项及默认值见 [`.env.example`](../.env.example)。配置文件含有密钥，不要提交到版本库或发给客户端。

<a id="trial"></a>

## 3. 前台试运行

先在前台运行一次，确认配置无误：

```bash
sudo -u crossdesk crossdesk_server --config /etc/crossdesk/crossdesk.env
```

`CROSSDESK_TLS=1` 时首次启动会生成 RSA 证书，需要等几秒钟。看到类似下面的日志即表示启动成功（`Generated self-signed certificates` 一行只在 TLS 模式出现）：

```text
CrossDesk Server v1.2.0 starting: config=/etc/crossdesk/crossdesk.env data_dir=/var/lib/crossdesk log_dir=/var/log/crossdesk
Generated self-signed certificates for EXTERNAL_IP; distribute /var/lib/crossdesk/certs/api.crossdesk.cn_root.crt to clients
Starting CrossDesk Signaling Server on port 9099, ...
```

按 `Ctrl+C` 停止。此时已生成（前三个证书文件仅在 `CROSSDESK_TLS=1` 时生成，默认模式只有数据库）：

```text
/var/lib/crossdesk/certs/api.crossdesk.cn_root.crt     # 分发给客户端的根证书
/var/lib/crossdesk/certs/api.crossdesk.cn_bundle.crt   # 服务端证书链
/var/lib/crossdesk/certs/api.crossdesk.cn.key          # 服务端私钥（0600）
/var/lib/crossdesk/db/crossdesk-server.db              # 数据库
```

如果启动失败，请参考[常见问题](#faq)。

<a id="systemd"></a>

## 4. 注册为 systemd 服务

创建 `/etc/systemd/system/crossdesk-server.service`：

```ini
[Unit]
Description=CrossDesk Server
After=network-online.target
Wants=network-online.target

[Service]
User=crossdesk
Group=crossdesk
ExecStart=/usr/local/bin/crossdesk_server --config /etc/crossdesk/crossdesk.env
Restart=on-failure
RestartSec=3
TimeoutStopSec=20
# 信令连接上限受文件描述符数量限制
LimitNOFILE=32768

# 安全加固：只允许写入数据和日志目录
NoNewPrivileges=true
ProtectSystem=strict
ProtectHome=true
PrivateTmp=true
ReadWritePaths=/var/lib/crossdesk /var/log/crossdesk

[Install]
WantedBy=multi-user.target
```

启用并启动：

```bash
sudo systemctl daemon-reload
sudo systemctl enable --now crossdesk-server
sudo systemctl status crossdesk-server
```

日志同时写入 `/var/log/crossdesk/crossdesk-server_YYYY-MM-DD.log` 和 systemd journal：

```bash
sudo journalctl -u crossdesk-server -f
```

修改数据或日志目录时，需同步修改配置文件和 `ReadWritePaths`。

<a id="coturn"></a>

## 5. 安装 Coturn（TURN 中继）

客户端优先 P2P 直连；处于对称 NAT 等网络、无法直连时，需要 TURN 中继转发媒体。安装 Coturn：

```bash
sudo apt-get update
sudo apt-get install -y coturn
```

将 `/etc/turnserver.conf` 替换为下面的内容，把尖括号中的值替换成 `crossdesk.env` 中**完全相同**的值：

```ini
listening-port=3478
listening-ip=<INTERNAL_IP>
relay-ip=<INTERNAL_IP>
external-ip=<EXTERNAL_IP>/<INTERNAL_IP>
min-port=50000
max-port=60000
fingerprint
use-auth-secret
static-auth-secret=<COTURN_AUTH_SECRET>
realm=crossdesk
no-tls
no-dtls
no-cli
no-multicast-peers
syslog
```

- `static-auth-secret` 必须与 `COTURN_AUTH_SECRET` 一致，否则客户端拿到的临时 TURN 凭据会被拒绝。
- 修改了 `COTURN_PORT`、`MIN_PORT`、`MAX_PORT`、`COTURN_REALM` 时，同步修改对应项。
- 客户端只使用 `stun:` / `turn:`（UDP / TCP），因此关闭了 TLS / DTLS 监听，Coturn 不需要读取服务端私钥。

配置文件含有密钥，收紧权限后启动：

```bash
sudo chown root:turnserver /etc/turnserver.conf
sudo chmod 640 /etc/turnserver.conf
sudo systemctl enable coturn
sudo systemctl restart coturn
sudo systemctl status coturn
```

部分旧版发行版软件包默认不启动 Coturn。如果服务未运行，检查 `/etc/default/coturn`，取消 `TURNSERVER_ENABLED=1` 的注释后重新启动。

<a id="firewall"></a>

## 6. 放通端口并配置反向代理

### 放通端口

服务器防火墙与云服务商的安全组**都需要**放通：

| 端口 | 协议 | 用途 |
| --- | --- | --- |
| `443` | TCP | 反向代理，对外的 WSS 信令、HTTPS 状态接口与管理后台 |
| `3478` | TCP + UDP | STUN / TURN |
| `50000–60000` | UDP | TURN 中继媒体 |

默认模式下信令端口 `9099` **不要**放通到公网，它是明文端口，只应由反向代理访问；只有 `CROSSDESK_TLS=1` 时才需要放通 `9099/TCP`。使用 ufw：

```bash
sudo ufw allow 443/tcp
sudo ufw allow 3478
sudo ufw allow 50000:60000/udp
```

使用 firewalld：

```bash
sudo firewall-cmd --permanent --add-port=443/tcp
sudo firewall-cmd --permanent --add-port=3478/tcp --add-port=3478/udp
sudo firewall-cmd --permanent --add-port=50000-60000/udp
sudo firewall-cmd --reload
```

<a id="reverse-proxy"></a>

### 反向代理（HTTPS / WSS）

默认 `CROSSDESK_TLS=0` 时，服务只提供明文 WS / HTTP。把域名解析到本机，用 nginx 或 Caddy 终结 TLS（证书可用 certbot、acme.sh 申请），再转发到 `http://127.0.0.1:9099`。WebSocket 信令、`/stats` 和 `/admin` 共用这个端口，一个 `location /` 即可。

nginx：

```nginx
# 放在 http 上下文（例如 conf.d/ 下的文件顶部）
map $http_upgrade $connection_upgrade {
    default upgrade;
    ''      close;
}

server {
    listen 443 ssl;
    server_name crossdesk.example.com;

    ssl_certificate     /etc/letsencrypt/live/crossdesk.example.com/fullchain.pem;
    ssl_certificate_key /etc/letsencrypt/live/crossdesk.example.com/privkey.pem;

    location / {
        proxy_pass http://127.0.0.1:9099;
        proxy_http_version 1.1;

        # WebSocket 升级
        proxy_set_header Upgrade    $http_upgrade;
        proxy_set_header Connection $connection_upgrade;

        proxy_set_header Host            $host;
        proxy_set_header X-Real-IP       $remote_addr;
        proxy_set_header X-Forwarded-For $proxy_add_x_forwarded_for;
        proxy_set_header X-Forwarded-Proto $scheme;

        # 空闲的 WebSocket 连接不要被代理过早断开
        proxy_read_timeout 3600s;
        proxy_send_timeout 3600s;
    }
}
```

Caddy（自动申请证书并转发 WebSocket）：

```caddyfile
crossdesk.example.com {
    reverse_proxy 127.0.0.1:9099
}
```

- **真实客户端 IP**：连接的 TCP 对端在 `CROSSDESK_TRUSTED_PROXIES`（默认 `127.0.0.1,::1`）中时，限流、登录风控和日志使用 `X-Forwarded-For`（从右向左跳过可信代理），没有则用 `X-Real-IP`；这类连接同时不受单来源握手准入限制，全局限制仍然生效。其他地址的连接不会采信这些请求头。
- 代理运行在 Docker 或另一台主机时，需要把它的地址 / 网段加入该列表，例如 `127.0.0.1,::1,172.16.0.0/12`，改后重启服务。设为空表示不信任任何代理。
- 如果你想省去反向代理，可在配置中设置 `CROSSDESK_TLS=1` 使用内置 TLS，此时按上表另外放通 `9099/TCP`，并按第 8 步导入根证书。

更多说明见[部署指南的反向代理一节](DEPLOYMENT.md#reverse-proxy)。

<a id="verify"></a>

## 7. 验证服务

先在服务器上直连明文端口，再通过反向代理的域名从**另一台机器**检查：

```bash
curl --fail http://127.0.0.1:9099/stats
curl --fail https://crossdesk.example.com/stats   # 替换为你的域名
```

**`CROSSDESK_TLS=1` 时**，检查 HTTPS 状态接口。证书只对 `EXTERNAL_IP` 有效，`--connect-to` 让 curl 按公网地址校验证书，但实际连接本机，从而避开云服务器访问自身公网 IP 的回环问题：

```bash
EXTERNAL_IP=203.0.113.10   # 替换为实际公网 IP
curl --fail --cacert /var/lib/crossdesk/certs/api.crossdesk.cn_root.crt \
  --connect-to "${EXTERNAL_IP}:9099:127.0.0.1:9099" \
  "https://${EXTERNAL_IP}:9099/stats"
```

返回 `{"active_connection_count":0, ...}` 之类的 JSON 即为正常。`CROSSDESK_TLS=1` 时，再从**另一台机器**访问 `https://<EXTERNAL_IP>:9099/stats`，确认安全组已放通（未导入根证书时浏览器会提示证书不受信任，属于正常现象）；默认模式则确认能通过反向代理的域名访问，且公网无法直接访问 `9099`。

管理后台地址为 `https://<反代域名>/admin`（`CROSSDESK_TLS=1` 时为 `https://<EXTERNAL_IP>:9099/admin`），账号密码见配置文件中的 `ADMIN_USERNAME` / `ADMIN_PASSWORD`。登录 Cookie 只在 HTTPS（`CROSSDESK_TLS=1`，或受信反向代理传入 `X-Forwarded-Proto: https`）下带 `Secure` 标志；明文 `http://IP:端口/admin` 也能登录，但密码与会话会以明文传输，仅建议在内网或调试时使用。

确认 Coturn 正在监听：

```bash
sudo ss -lntup | grep -E ':(9099|3478)\b'
```

<a id="clients"></a>

## 8. 配置客户端

1. 在桌面端打开 **设置 → 常规 → 自建服务配置**，填写反向代理的域名和端口（通常为 `443`），勾选启用并**保存**。控制端与被控端必须使用同一台服务器。反向代理使用公共受信任证书（如 Let's Encrypt）时，客户端**无需导入任何根证书**。
2. 仅 `CROSSDESK_TLS=1` 时：将服务器上的 `/var/lib/crossdesk/certs/api.crossdesk.cn_root.crt` 复制到各客户端，导入系统信任库（各平台的导入命令见 [客户端连接与证书](DEPLOYMENT.md#clients)），客户端填写 `EXTERNAL_IP` 和信令端口 `9099`。
3. TURN 地址和临时凭据由服务端下发，客户端不需要配置 TURN 或任何密钥。

最后用两台客户端实际发起一次远程控制，确认连接正常。

<a id="maintenance"></a>

## 9. 日常维护

### 备份

需要备份的只有配置文件和数据目录：

```bash
sudo systemctl stop crossdesk-server
sudo tar czf crossdesk-backup-$(date +%F).tar.gz /etc/crossdesk /var/lib/crossdesk
sudo systemctl start crossdesk-server
```

数据库使用 WAL 模式，停止服务后再备份可以得到一致的快照。

### 升级

升级前先备份。新版本可能升级数据库中的密码摘要，旧版本无法识别升级后的记录，**回滚必须同时恢复升级前的数据目录**。

```bash
curl -fLo crossdesk_server.new \
  "https://github.com/hor1zon777/crossdesk-server/releases/download/<新版本tag>/crossdesk_server-linux-${ARCH}"
chmod +x crossdesk_server.new && ./crossdesk_server.new --version
sudo install -m 755 crossdesk_server.new /usr/local/bin/crossdesk_server
sudo systemctl restart crossdesk-server
```

升级前请阅读对应版本的 Release 说明，并核对客户端版本兼容性。

> **TLS 默认值变化：** 旧版始终启用内置 TLS，新版默认 `CROSSDESK_TLS=0`。如果你的配置文件里没有 `CROSSDESK_TLS`，手动升级到新版后服务会切换为明文 WS / HTTP，客户端将无法连接；请先在配置中添加 `CROSSDESK_TLS=1` 保持原行为（一键安装脚本升级时加 `--tls`），或先部署好反向代理再改用默认模式。

### 轮换证书（仅 `CROSSDESK_TLS=1`）

默认模式的证书由反向代理管理，按其工具（certbot / Caddy 等）自动续期即可。启用内置 TLS 时，自动生成的服务端证书有效期为 825 天。到期前生成一套新证书，替换后重启：

```bash
sudo crossdesk_server --generate-certs <EXTERNAL_IP> /var/lib/crossdesk/certs.new
# 先把 certs.new 中的 api.crossdesk.cn_root.crt 分发给所有客户端并信任
sudo systemctl stop crossdesk-server
sudo mv /var/lib/crossdesk/certs /var/lib/crossdesk/certs.old
sudo mv /var/lib/crossdesk/certs.new /var/lib/crossdesk/certs
sudo chown -R crossdesk:crossdesk /var/lib/crossdesk/certs
sudo systemctl start crossdesk-server
```

使用自己的域名证书时，把证书链和私钥分别放到 `api.crossdesk.cn_bundle.crt` 和 `api.crossdesk.cn.key`，并确保 `crossdesk` 用户可读。`CROSSDESK_TLS=1` 时，服务运行时每 30 秒检测一次证书文件变化并自动重新加载。

### 修改配置

编辑 `/etc/crossdesk/crossdesk.env` 后执行 `sudo systemctl restart crossdesk-server`。`CROSSDESK_TLS=1` 时，修改 `EXTERNAL_IP` **不会**重新生成已有证书，需要按上面的步骤轮换证书。

### 卸载

```bash
sudo systemctl disable --now crossdesk-server
sudo rm /etc/systemd/system/crossdesk-server.service /usr/local/bin/crossdesk_server
sudo systemctl daemon-reload
# 确认已备份后再删除数据：
# sudo rm -rf /var/lib/crossdesk /var/log/crossdesk /etc/crossdesk
# sudo userdel crossdesk
```

日志保留、离线设备清理、容量调优等更多运维说明见 [运维与故障排查](OPERATIONS.md)。

<a id="migrate"></a>

## 10. 从 Docker Compose 迁移

二进制与 Docker 镜像使用相同的目录结构和配置项，可以直接复用原有数据：

1. 在 Compose 部署目录执行 `sudo docker compose down`，并备份 `.env` 和数据目录。
2. 按第 1 步安装二进制，按第 2 步创建 `crossdesk` 用户。
3. 将原 `.env` 复制为 `/etc/crossdesk/crossdesk.env`。其中的 `CROSSDESK_DATA_DIR` / `CROSSDESK_LOG_DIR` 原本就是宿主机路径，二进制会直接使用；`CROSSDESK_IMAGE`、`COTURN_IMAGE` 等仅供 Compose 使用的配置会被忽略。
4. 修正目录所有者：`sudo chown -R crossdesk:crossdesk /var/lib/crossdesk /var/log/crossdesk`（自定义目录时替换路径）。
5. 按第 4、5 步配置 systemd 和 Coturn。旧版 Compose 的 `.env` 通常没有 `CROSSDESK_TLS`，而新版默认关闭内置 TLS：要沿用原有证书和客户端配置，请在 `crossdesk.env` 中添加 `CROSSDESK_TLS=1`，此时原有证书继续有效，客户端无需重新导入根证书；也可以改为按第 6 步配置反向代理，并让客户端指向代理域名。

<a id="faq"></a>

## 常见问题

**`EXTERNAL_IP must be set to generate the TLS certificate`**
仅在 `CROSSDESK_TLS=1` 时出现：配置文件中 `EXTERNAL_IP` 为空，或没有加载到配置文件。检查 `--config` 路径，并确认 `crossdesk` 用户可以读取该文件。

**启动时报 `CROSSDESK_TLS` 取值无效**
`CROSSDESK_TLS` 只接受 `1/true/yes/on` 或 `0/false/no/off`（或留空），其他值会使启动失败。

**`cannot read config file`**
配置文件不存在或权限不足。按第 2 步执行 `chown root:crossdesk` 和 `chmod 640`。

**`cannot create directory ...: Permission denied`**
数据或日志目录不属于运行用户。执行 `sudo chown -R crossdesk:crossdesk /var/lib/crossdesk /var/log/crossdesk`；使用 systemd 时，还需检查 `ReadWritePaths` 是否包含这些目录。

**`version 'GLIBC_2.xx' not found`**
系统的 glibc 过旧。请升级到 Ubuntu 22.04 / Debian 12 或更新版本，或者自行[从源码构建](DEPLOYMENT.md#build)。

**启动时报端口占用（`Address already in use`）**
用 `sudo ss -lntp | grep 9099` 找到占用端口的进程，或修改 `CROSSDESK_SERVER_PORT`（客户端和防火墙同步修改）。

**日志提示 `Configured connection capacity reduced by process nofile limit`**
文件描述符上限过低。systemd 部署检查 `LimitNOFILE`；前台运行时可先执行 `ulimit -n 32768`。

**客户端无法连接服务器**
依次检查：安全组和防火墙是否放通反向代理的 `443/TCP`（`CROSSDESK_TLS=1` 时为 `9099/TCP`）；客户端填写的是反向代理的域名和端口（`CROSSDESK_TLS=1` 时为证书中的 `EXTERNAL_IP`）；代理证书是否受信任（`CROSSDESK_TLS=1` 时根证书是否已导入**系统**信任库）；两端是否都启用并保存了自建服务配置。升级后突然全部连不上，先确认是否因配置缺少 `CROSSDESK_TLS` 而切换成了明文模式。

**能连上服务器，但远程画面无法建立或很快断开**
通常是 TURN 不可用：确认 Coturn 正在运行，`static-auth-secret` 与 `COTURN_AUTH_SECRET` 一致，`3478` 和 `50000–60000/UDP` 已放通，`external-ip` 填写正确。

**通过反向代理连接立即断开，或返回 400 / 502**
检查代理是否带上 `Upgrade` / `Connection` 头并使用 `proxy_http_version 1.1`，上游是否是 `http://127.0.0.1:9099`（不是 `https://`），以及代理能否访问该端口。空闲连接被断开时调大 `proxy_read_timeout`。

**日志和限流里看到的客户端 IP 全是 `127.0.0.1`**
代理没有传 `X-Forwarded-For` / `X-Real-IP`，或代理地址不在 `CROSSDESK_TRUSTED_PROXIES` 中（代理在 Docker 或另一台主机时需要加入其地址 / 网段）。

**管理后台登录后立即退回登录页**
经反向代理访问时请确认代理传入了 `X-Forwarded-Proto`（nginx 示例已包含）；明文 `http://IP:端口/admin` 也可登录，但不加密。

**忘记管理员密码**
查看或修改配置文件中的 `ADMIN_PASSWORD`，然后重启服务。
