# 部署与构建指南

[返回项目首页](../README.md) · [English](DEPLOYMENT_EN.md)

[单文件部署](#single-binary) · [Docker 部署](#运行服务) · [ICE 节点](#ice) · [反向代理](#reverse-proxy) · [客户端与证书](#clients) · [状态接口](#stats) · [源码构建](#build)

<a id="single-binary"></a>

## 单文件部署（无需 Docker）

> 第一次部署建议直接按 [二进制部署教程](BINARY_DEPLOYMENT.md) 逐步操作，本节为参考摘要。

`crossdesk_server` 是自包含的单个可执行文件：管理后台页面已内嵌，首次启动会自动创建数据 / 日志目录并初始化数据库，不需要额外脚本、`openssl` 命令或 SQLite 运行库。内置 TLS 默认**关闭**（`CROSSDESK_TLS=0`），服务只监听明文 WS / HTTP，对外的 `wss://` / `https://` 由你的[反向代理](#reverse-proxy)提供；设置 `CROSSDESK_TLS=1` 才会启用 WSS / HTTPS 并按 `EXTERNAL_IP` 自动生成自签名证书。发布的 Linux 二进制只依赖 glibc（Ubuntu 22.04 / Debian 12 及更新的发行版可直接运行）。

### 1. 下载并生成配置

从 [GitHub Release](https://github.com/hor1zon777/crossdesk-server/releases) 下载对应架构的二进制（`crossdesk_server-linux-amd64` 或 `crossdesk_server-linux-arm64`）：

```bash
curl -fLo crossdesk_server \
  https://github.com/hor1zon777/crossdesk-server/releases/latest/download/crossdesk_server-linux-amd64
sudo install -m 755 crossdesk_server /usr/local/bin/crossdesk_server

sudo mkdir -p /etc/crossdesk
sudo crossdesk_server --init-config /etc/crossdesk/crossdesk.env
```

`--init-config` 会生成权限为 `0600` 的配置文件，自动填入随机的 `COTURN_AUTH_SECRET`、`COTURN_STATELESS_NONCE_SECRET` 和管理后台密码 `ADMIN_PASSWORD`，并探测本机地址写入 `INTERNAL_IP`；模板中还包含 `CROSSDESK_TLS=0` 与 `CROSSDESK_TRUSTED_PROXIES=127.0.0.1,::1`。编辑该文件，**填写 `EXTERNAL_IP`（公网 IP）**并核对 `INTERNAL_IP`。不带文件参数时模板输出到标准输出；已存在的文件不会被覆盖。

### 2. 启动

```bash
sudo crossdesk_server --config /etc/crossdesk/crossdesk.env
```

| 参数 | 说明 |
| --- | --- |
| `-c, --config <文件>` | 加载 dotenv 格式配置；未指定时依次尝试 `CROSSDESK_CONFIG` 环境变量和当前目录的 `crossdesk.env` |
| `-p, --port <端口>` | 信令端口（默认明文 WS / HTTP，`CROSSDESK_TLS=1` 时为 WSS / HTTPS）；也可用 `CROSSDESK_SERVER_PORT`，均未设置时为 `9090`（生成的模板为 `9099`） |
| `--data-dir <目录>` | 数据库目录（`CROSSDESK_TLS=1` 时含证书）；也可用 `CROSSDESK_DATA_DIR`，默认 `/var/lib/crossdesk` |
| `--log-dir <目录>` | 日志目录；也可用 `CROSSDESK_LOG_DIR`，默认 `/var/log/crossdesk` |
| `--generate-certs <IP或域名> <目录>` | 在指定目录生成一套新证书（仅用于 `CROSSDESK_TLS=1` 的[轮换](#certificate-rotation)），不覆盖已有文件 |
| `--init-config [文件]` | 生成带随机密钥的配置模板 |

优先级：命令行参数 > 进程环境变量 > 配置文件 > 默认值。配置项与 [`.env.example`](../.env.example) 完全相同，同一份文件也可以直接作为 Compose 的 `.env` 使用。以普通用户运行时，把 `--data-dir` / `--log-dir` 指向有写权限的目录即可。

启动后服务在 `CROSSDESK_SERVER_PORT` 上提供明文 WS / HTTP，请继续按[反向代理](#reverse-proxy)配置 HTTPS 入口；不想使用反代时，在配置中设置 `CROSSDESK_TLS=1` 改用内置 TLS。

### 3. 注册为 systemd 服务

```ini
# /etc/systemd/system/crossdesk-server.service
[Unit]
Description=CrossDesk Server
After=network-online.target
Wants=network-online.target

[Service]
ExecStart=/usr/local/bin/crossdesk_server --config /etc/crossdesk/crossdesk.env
Restart=on-failure
LimitNOFILE=32768
TimeoutStopSec=20

[Install]
WantedBy=multi-user.target
```

```bash
sudo systemctl daemon-reload
sudo systemctl enable --now crossdesk-server
sudo systemctl status crossdesk-server
```

应用日志写入 `CROSSDESK_LOG_DIR`，同时输出到 journal。`LimitNOFILE` 决定信令连接上限，未调高时程序会按文件描述符上限自动降低 `CROSSDESK_MAX_CONNECTIONS` 并记录警告。

### 4. TURN 中继（Coturn）

客户端无法 P2P 直连时需要 TURN 中继。单文件部署时可直接使用发行版的 Coturn：`sudo apt-get install -y coturn`，然后写入 `/etc/turnserver.conf`，其中的值必须与 `crossdesk.env` 一致：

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
```

客户端只使用 `stun:` / `turn:`（UDP / TCP），因此这里关闭了 TLS / DTLS 监听，Coturn 无需读取服务端私钥。保存后执行 `sudo systemctl enable coturn && sudo systemctl restart coturn`。也可以只用 Docker 运行 Coturn，参见 [compose.yaml](../compose.yaml) 中的 `coturn` 服务。

防火墙与云安全组需要放通的端口见[下文](#3-放通端口并启动)。随后按[反向代理](#reverse-proxy)配置 HTTPS 入口，再按[客户端连接](#clients)配置客户端（`CROSSDESK_TLS=1` 时还需分发 `${CROSSDESK_DATA_DIR}/certs/api.crossdesk.cn_root.crt`）。

<a id="运行服务"></a>

## 运行服务（Docker Compose）

### 1. 准备部署配置

在已安装 **Docker Engine 和 Compose 插件**的 Linux 服务器上操作，先确认 `docker compose version` 可用。Compose 使用主机网络；`INTERNAL_IP` 必须是宿主机实际可绑定的地址。

从同一个 [GitHub Release](https://github.com/kunkundi/crossdesk-server/releases) 下载 **`compose.yaml`** 和 **`env.example`**，放在单独的部署目录中。在该目录执行：

```bash
cp env.example .env
```

也可以用镜像直接生成已填好随机密钥的 `.env`（之后仍需填写 `EXTERNAL_IP` 并核对 `INTERNAL_IP`，容器内探测到的地址可能不准确）：

```bash
sudo docker run --rm --network host crossdesk/crossdesk-server:<发布tag> --init-config > .env
```

Release 附件中的 `env.example` 已固定对应镜像 tag。源码仓库中的文件名是 [`.env.example`](../.env.example)，其镜像值为 `latest`；使用它时请自行选择固定发布 tag。后续 Compose 命令都在配置目录执行。

### 2. 编辑 `.env`

用文本编辑器填写以下配置，替换所有示例地址。云服务器存在公网 NAT 时，公网和内网 IP 通常不同；公网 IP 直接配置在网卡上时，两项可以相同。

| 配置 | 用途 / 默认值 |
| --- | --- |
| `CROSSDESK_IMAGE` | 使用与部署文件配套的固定发布 tag |
| `EXTERNAL_IP` | 公网 IP，用于默认 STUN / TURN 地址；`CROSSDESK_TLS=1` 时还用于自动证书生成 |
| `INTERNAL_IP` | Coturn 监听和中继使用的本机网卡 IP |
| `CROSSDESK_SERVER_PORT` | 信令 / 状态接口 / 管理后台共用端口，Compose 默认 `9099`；默认明文 WS / HTTP |
| `CROSSDESK_TLS` | 内置 TLS 开关，默认 `0`：明文 WS / HTTP，由[反向代理](#reverse-proxy)提供 `wss://` / `https://`；`1` / `true` / `yes` / `on`：服务直接提供 WSS / HTTPS 并生成自签名证书；`0` / `false` / `no` / `off` / 留空：关闭；其他值会使启动失败 |
| `CROSSDESK_TRUSTED_PROXIES` | 可信反向代理的 IP 或 CIDR，逗号或空格分隔，默认 `127.0.0.1,::1`；设为空表示不信任任何代理。详见[反向代理](#reverse-proxy) |
| `COTURN_PORT` | STUN / TURN 端口，默认 `3478` |
| `MIN_PORT` / `MAX_PORT` | TURN 媒体端口范围，默认 `50000`–`60000` |
| `COTURN_AUTH_SECRET` | 信令服务与 Coturn 共享的签名密钥，不填入客户端 |
| `COTURN_STATELESS_NONCE_SECRET` | 独立的 nonce 密钥，生成后持久保存 |
| `CROSSDESK_DATA_DIR` | 数据（`CROSSDESK_TLS=1` 时含证书）的宿主机目录，默认 `/var/lib/crossdesk` |
| `CROSSDESK_LOG_DIR` | 业务日志的宿主机目录，默认 `/var/log/crossdesk` |

使用 `--init-config` 生成的 `.env` 已包含两个密钥；手动填写时，分别运行两次下面的命令，将两个不同的输出填入上述两个密钥字段：

```bash
openssl rand -hex 32
openssl rand -hex 32
```

可选项 `COTURN_PUBLIC_HOST` 用于向客户端公布独立的 TURN 域名 / IP，留空时使用 `EXTERNAL_IP`。`COTURN_CREDENTIAL_TTL_SECONDS` 默认 `3600` 秒，范围为 `60`–`86400`；`COTURN_LOG_LEVEL` 默认 `warning`，`COTURN_MEMORY_LIMIT` 默认 `512m`。完整参数见 [环境变量示例](../.env.example)。

客户端登录和会话协商时由信令服务签发临时 TURN 用户名、密码；不要在客户端或 Web 页面中配置服务器共享密钥。更新服务端时同时核对客户端的版本兼容性。

### 3. 放通端口并启动

防火墙及云安全组需要允许：

| 端口 | 协议 | 用途 |
| --- | --- | --- |
| `443`（反向代理） | TCP | 对外的 WSS、状态接口与管理后台，由反向代理监听 |
| `CROSSDESK_SERVER_PORT`，默认 `9099` | TCP | 信令端口；默认明文，**只让反向代理访问，不要放通到公网**；仅 `CROSSDESK_TLS=1` 时才需对外放通 |
| `COTURN_PORT`，默认 `3478` | TCP / UDP | STUN / TURN |
| `MIN_PORT`–`MAX_PORT`，默认 `50000`–`60000` | UDP | TURN 中继媒体 |

保存 `.env` 后执行：

```bash
sudo docker compose config -q
sudo docker compose pull
sudo docker compose up -d --no-build
sudo docker compose ps
```

`crossdesk_server` 首次启动会创建数据库（`CROSSDESK_TLS=1` 时同时生成证书）。Coturn 容器不再挂载证书，以 `--no-tls --no-dtls` 运行，与二进制部署一致；客户端只使用 UDP / TCP 的 `turn:`，从未接受过 `turns:`。Compose 的健康检查只确认密钥存在（开启 TLS 时另需证书文件存在），还需通过下文的状态接口及实际客户端连接验证服务。

> **升级提示：** 旧版始终启用内置 TLS，新版默认关闭。用旧 `.env` 升级 Compose 部署前，必须先在 `.env` 中添加 `CROSSDESK_TLS=1`，否则服务会切换为明文 WS / HTTP，原有客户端将无法连接；确认要迁移到反向代理后再改为 `0`。一键安装脚本升级时，配置缺少 `CROSSDESK_TLS` 会写入 `CROSSDESK_TLS=0` 并提示，需保持内置 TLS 请加 `--tls`。

本文连接示例均使用 Compose 默认端口 **9099**；如果修改了端口，后续 URL 和客户端配置也要一起修改。直接运行二进制且不传端口参数时，程序默认使用 **9090**。

<a id="ice"></a>

### 会话 ICE 节点

默认根据 `COTURN_PUBLIC_HOST`（为空时用 `EXTERNAL_IP`）和 `COTURN_PORT` 下发 STUN、UDP / TCP TURN 节点。需要自定义完整列表时，在 `.env` 设置 `CROSSDESK_ICE_SERVERS`；它会**替代默认列表**，不是追加。示例：

```dotenv
CROSSDESK_ICE_SERVERS='[{"urls":["stun:203.0.113.10:3478"]},{"urls":["turn:203.0.113.10:3478?transport=udp","turn:203.0.113.10:3478?transport=tcp"]}]'
```

将示例 IP 换成实际地址。TURN 条目未提供 `shared_secret` 时使用 `COTURN_AUTH_SECRET`；单独指定的密钥必须与对应 TURN 服务一致，只保存在服务端。变量未设置或留空时使用默认列表；显式 `[]` 表示不下发 STUN / TURN，仅允许本地候选。

当前解析器支持 `stun:` 和 `turn:`，TURN 可选择 UDP / TCP，STUN URL 不接受 `transport` 参数；原生 ICE 路径暂不支持 `turns:`。配置最多 16 个条目、合计 32 个 URL，STUN / TURN 各最多 8 个不同节点；非法配置会阻止启动。校验规则见 [配置签发实现](../src/ice_server_config_issuer.cpp)。

上报 `ice_config_version: 1` 的客户端接收带有效期的完整会话配置，替代本地 ICE 列表；服务端同时保留旧临时 TURN 凭据以兼容相应旧客户端。备用 STUN / TURN 也应在这里配置，让原生端和 Web 使用相同节点。修改 `.env` 后重新创建信令容器；改地址不会迁移已建立的媒体路径。

<a id="reverse-proxy"></a>

## 反向代理（HTTPS / WSS）

默认 `CROSSDESK_TLS=0` 时，服务只监听明文 WS / HTTP。公网访问请经过你自己的 HTTPS 反向代理（nginx、Caddy 等）：由代理持有域名证书（如 Let's Encrypt）并终结 TLS，再转发到 `http://127.0.0.1:9099`（替换为实际的 `CROSSDESK_SERVER_PORT`）。信令 WebSocket、`/stats`、`/api/stats` 和 `/admin` 共用同一端口，一个 `location /` 即可。

### nginx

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

### Caddy

```caddyfile
crossdesk.example.com {
    reverse_proxy 127.0.0.1:9099
}
```

Caddy 自动申请证书、转发 WebSocket 并附加 `X-Forwarded-For`，默认配置即可。

### 可信代理与真实客户端 IP

服务端按 TCP 对端地址判断连接是否来自可信代理。对端在 `CROSSDESK_TRUSTED_PROXIES`（逗号或空格分隔的 IP / CIDR，默认 `127.0.0.1,::1`）中时，限流、登录风控和日志使用的客户端 IP 取自 `X-Forwarded-For`（从右向左跳过可信代理）；没有该头时取 `X-Real-IP`。**来自其他地址的连接不会采信这些请求头**，伪造无效。

- 这类连接同时**不受**单来源握手准入限制（`CROSSDESK_HANDSHAKE_SOURCE_*`）约束，全局限制仍然生效。
- 代理运行在 Docker 容器中或另一台主机时，需要把它的地址 / 网段加入列表，例如 `CROSSDESK_TRUSTED_PROXIES=127.0.0.1,::1,172.16.0.0/12`；否则所有请求都会被当作代理本机的 IP，共享同一份来源额度。
- 设为空表示不信任任何代理，所有连接按 TCP 对端 IP 计算。

### 端口与防火墙

信令端口只需要让反向代理访问：防火墙与云安全组放通代理的 `443/TCP`，**不要把明文信令端口（默认 `9099`）暴露到公网**。管理后台建议经 `https://<反代域名>/admin` 访问。登录 Cookie 只在 HTTPS（`CROSSDESK_TLS=1`，或受信反向代理传入 `X-Forwarded-Proto: https`）下带 `Secure` 标志；明文 `http://IP:端口/admin` 也能登录，但密码与会话会以明文传输，仅建议在内网或调试时使用。

### 升级与回退

旧版始终启用内置 TLS，新版默认关闭：

- 一键安装脚本升级时，若配置中没有 `CROSSDESK_TLS`，会写入 `CROSSDESK_TLS=0`（明文，需配合反向代理）；要保持原行为请加 `--tls`。
- Docker Compose 用户需自行在 `.env` 中添加 `CROSSDESK_TLS=1`，否则服务会切换为明文模式。
- 想改用反向代理时，部署好代理并让客户端指向代理域名后，再把 `CROSSDESK_TLS` 改为 `0` 并重启。

<a id="clients"></a>

## 客户端连接与证书

默认（`CROSSDESK_TLS=0`）下，客户端连接[反向代理](#reverse-proxy)的域名，证书由代理管理；代理使用公共受信任证书（如 Let's Encrypt）时，客户端**无需导入任何根证书**。以下“信任自己的服务器证书”和“更换旧版自动生成的证书”仅适用于 `CROSSDESK_TLS=1`。

### 配置控制端与被控端

1. 在桌面端打开 **设置 → 常规 → 自建服务配置**。
2. 填写反向代理的域名及端口（通常为 `443`；`CROSSDESK_TLS=1` 时填 `EXTERNAL_IP` 与信令端口 `9099`），确认后返回。地址不带协议和路径；当前版本由服务端下发 TURN 地址，无需单独填写 TURN 端口。
3. 勾选 **自建服务配置**，点击设置窗口的 **保存**。控制端与被控端使用同一套服务。
4. 重新连接客户端（`CROSSDESK_TLS=1` 时需先信任根证书），等待连接服务器成功，使用被控端当前显示的 ID 和密码连接。

`CROSSDESK_TLS=1` 时，桌面端使用**系统信任库**，此弹窗没有证书文件选择器。切换服务器后重新核对设备 ID；当前桌面端自动启用 SRTP，可与浏览器互通。

- **Web：** 在主脚本加载前设置 `window.CROSSDESK_CONFIG.signalingUrl`，详见 [Web 部署指南](https://github.com/kunkundi/crossdesk-web-client/blob/HEAD/docs/DEPLOYMENT.md#configuration)。经反向代理且使用公共受信任证书时，浏览器无需额外操作；`CROSSDESK_TLS=1` 时浏览器同样需要信任 WSS 证书。会话 ICE 节点由服务端下发。
- **原生移动端：** 在应用的服务器设置中填写同一信令主机与端口（反向代理的域名与 `443`）。证书处理受平台影响，建议使用系统受信任 CA 签发的证书（反向代理配合 Let's Encrypt 即可满足），尤其是 Android；具体见 [iOS](https://github.com/kunkundi/crossdesk/tree/HEAD/apps/ios) 和 [Android](https://github.com/kunkundi/crossdesk/tree/HEAD/apps/android) 应用说明。

### 信任自己的服务器证书（仅 `CROSSDESK_TLS=1`）

内置 TLS 的证书默认位于 `${CROSSDESK_DATA_DIR}/certs/`：

| 文件 | 用途 |
| --- | --- |
| `api.crossdesk.cn_root.crt` | 分发到客户端的根证书 |
| `api.crossdesk.cn_bundle.crt` | 服务端证书链 |
| `api.crossdesk.cn.key` | 服务端私钥，保留在服务器 |

这些是程序约定的**文件名**，不要求服务器使用 `api.crossdesk.cn` 域名。程序首次启动时自动生成证书，只将 `EXTERNAL_IP` 写入证书的主题备用名称（IP 写为 IP 地址，域名写为 DNS 名称）；客户端应使用该地址。使用自定义域名时，需提供包含该域名的有效证书链和私钥，分别放到 `bundle.crt` 和 `.key` 对应的上述路径。

启动时会复用已有证书。升级程序 / 镜像或修改配置中的 IP 后，原证书仍会生效。使用受系统信任的 CA 证书时通常无需额外导入根证书。

将自己部署的 `api.crossdesk.cn_root.crt` 复制到客户端后，按平台导入系统信任库：

```powershell
# Windows：管理员 PowerShell，替换为实际文件路径
certutil -addstore "Root" "C:\path\to\api.crossdesk.cn_root.crt"
```

```bash
# Ubuntu / Debian
sudo cp /path/to/api.crossdesk.cn_root.crt /usr/local/share/ca-certificates/
sudo update-ca-certificates
```

```bash
# macOS
sudo security add-trusted-cert -d -r trustRoot \
  -k /Library/Keychains/System.keychain /path/to/api.crossdesk.cn_root.crt
```

在 iPhone 或 iPad 上手动安装根证书描述文件后，打开 **设置 → 通用 → 关于本机 → 证书信任设置**，为该根证书启用完全信任。

<a id="certificate-rotation"></a>

### 更换旧版自动生成的证书（仅 `CROSSDESK_TLS=1`）

旧版脚本签发的服务器证书有效期为 3650 天，即使设备已信任根证书，iOS 仍会拒绝连接。可用 `openssl x509 -in api.crossdesk.cn_bundle.crt -noout -dates` 查看服务器证书的起止日期。当前版本签发的服务器证书有效期为 825 天，请在到期前换证。

1. 在服务器上运行 `crossdesk_server --generate-certs <EXTERNAL_IP> <新建空目录的绝对路径>`，将两个参数替换为实际值；Docker 部署可执行 `sudo docker run --rm -v <新目录>:/out crossdesk/crossdesk-server:<发布tag> --generate-certs <EXTERNAL_IP> /out`。每次生成一套新证书，不会覆盖已有文件。
2. 将新目录中的 `api.crossdesk.cn_root.crt` 分发给所有客户端并启用信任，切换前保留对旧根证书的信任。
3. 停止服务（Compose 为 `sudo docker compose down`，systemd 为 `sudo systemctl stop crossdesk-server`）。将 `${CROSSDESK_DATA_DIR}/certs` 移到备份位置，把新目录放到原来的 `certs` 路径，然后重新启动服务。
4. 使用配置的 IP 重新连接。确认客户端均可连接后移除旧根证书的信任。如需回退，停止服务、恢复备份的证书目录，再启动服务。

<a id="stats"></a>

## 服务状态接口

`GET /stats` 和 `GET /api/stats` 与信令共用同一端口（默认为明文 HTTP，经反向代理对外为 HTTPS），**无需管理登录**，返回汇总统计并允许跨域读取。默认模式下，可在服务器上直连明文端口，或通过反向代理的域名检查：

```bash
curl --fail http://127.0.0.1:9099/stats
curl --fail https://crossdesk.example.com/stats
```

`CROSSDESK_TLS=1` 时使用 HTTPS 与本次部署的根证书；替换示例 IP，若调整了数据目录也需修改根证书路径：

```bash
curl --fail --cacert /var/lib/crossdesk/certs/api.crossdesk.cn_root.crt \
  https://203.0.113.10:9099/stats
```

`CROSSDESK_TLS=1` 且使用受信任 CA 的域名证书时：

```bash
curl --fail https://your-domain.example.com:9099/stats
```

| 字段 | 含义 |
| --- | --- |
| `online_device_count` | 当前在线原生设备总数（电脑 + 移动端），排除 `web-*` 与 `C-*` |
| `online_pc_client_count` | 当前在线电脑客户端数，未上报平台的原生设备也计入此项 |
| `online_mobile_client_count` | 当前在线 iOS / Android 客户端数，按已上报平台识别，排除 `web-*` 与 `C-*` |
| `online_web_client_count` | 当前在线 `web-*` 客户端数 |
| `online_cli_client_count` | 在线 `cli-*` 控制端数量 |
| `active_connection_count` | 活动远控连接数，按 host 与各 guest 的连接分别计数 |
| `online_duration_seconds` | 当前在线设备的本次在线时长合计 |

服务端不再统计或返回累计在线、累计控制、累计被控时长。旧数据库中的对应列保留但停止读写，新数据库不创建这些列；本次在线与远控时长继续提供。

时长单位为秒。管理后台的明细接口使用 `/api/admin/*`，需要管理登录；公共状态接口不会返回设备明细。

<a id="build"></a>

## 从源码构建

CI 在 **Ubuntu 22.04、amd64 / arm64** 上构建。安装 Git、C++17 编译工具链和 [Xmake](https://xmake.io/guide/quick-start.html)；第三方 C++ 依赖由 Xmake 下载。下面的 Linux 依赖命令与 CI 基线一致：

```bash
sudo apt-get update
sudo apt-get install -y ca-certificates git curl unzip build-essential

git clone https://github.com/kunkundi/crossdesk-server.git
cd crossdesk-server
xmake f -c -m release -y
xmake b -vy crossdesk_server
```

首次构建前需确保 `xmake --version` 可用。其他系统的源码配置见 [xmake.lua](../xmake.lua)，当前发布流程只提供 Linux 二进制与容器镜像。构建时 `src/admin/web` 下的管理后台资源会自动内嵌进二进制；Linux 上静态链接 C++ 运行库、OpenSSL 与 SQLite，产物只依赖 glibc。

单文件启动相关的回归测试（配置解析、证书生成、目录准备）：

```bash
xmake b bootstrap_test
xmake r bootstrap_test
```切换 Debug 使用 `xmake f -m debug`；`xmake r -d crossdesk_server` 表示使用调试器运行。

认证队列回归与旧协议 WSS 集成测试（需要 Python 3、`websockets>=15` 和 `openssl` 命令）：

```bash
xmake b credential_queue_test credential_server_fixture
xmake r credential_queue_test
# 按当前平台、架构和构建模式替换 fixture 路径。
python3 tests/credential_server_integration.py \
  --fixture build/linux/x86_64/release/credential_server_fixture --clients 2100
```

测试在临时目录创建独立证书与数据库，验证来源等待超过 15 秒、断线释放名额、队列到期，以及集中登录、停服和重启后的再次登录。所有登录都执行真实 Argon2id 校验，模拟客户端不重试登录；TCP/TLS 握手并发限制为 64，避免本机 listen 队列先溢出。集中登录用例提高回环 IP 的来源额度，来源限额另有独立用例；结果不代表默认配置允许同一 IP 下 2100 台设备同时接纳，也不代表生产机器性能。

### 构建自己的运行镜像

Dockerfile **只打包已编译的单个 Linux 二进制**，镜像中不再包含启动脚本。先在与目标镜像架构相同的 Ubuntu 22.04 环境完成 Release 编译，再在仓库根目录执行：

```bash
# amd64；arm64 将 x86_64 替换为 arm64
install -Dm755 build/linux/x86_64/release/crossdesk_server dist/crossdesk_server
sudo docker build -f docker/dockerfile -t crossdesk-server:local .
```

在仓库根目录将 `.env.example` 复制为 `.env`，按部署章节填写配置，并将 `CROSSDESK_IMAGE` 设为 `crossdesk-server:local`。然后执行：

```bash
sudo docker compose config -q
sudo docker compose pull coturn
sudo docker compose up -d --no-build
```

不使用 Docker 时直接运行构建产物即可，参见[单文件部署](#single-binary)。

### CI 测试镜像

默认分支成功构建后发布多架构 `crossdesk/crossdesk-server:test`，该 tag 随后续构建变化。测试环境可在 `.env` 中设置 `CROSSDESK_IMAGE=crossdesk/crossdesk-server:test`，再执行部署章节的拉取与启动命令。正式部署使用固定发布 tag。发布产物与镜像流程见 [CI 工作流](../.github/workflows/build.yml)。
