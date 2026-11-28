# CrossDesk Server

为 [CrossDesk](https://github.com/kunkundi/crossdesk) 提供设备注册、在线状态、远程会话信令与临时 TURN 凭据，内置 Web 管理后台。信令默认以明文 WS / HTTP 监听，由你的 HTTPS 反向代理（nginx / Caddy 等）对外提供 `wss://`，也可开启内置 TLS；设备资料、在线状态与活动会话使用 SQLite 持久化。

[English](README_EN.md) · [下载发布配置](https://github.com/kunkundi/crossdesk-server/releases) · [Docker 镜像](https://hub.docker.com/r/crossdesk/crossdesk-server/tags) · [客户端](https://github.com/kunkundi/crossdesk) · [Web 客户端](https://github.com/kunkundi/crossdesk-web-client)

[![Build](https://github.com/kunkundi/crossdesk-server/actions/workflows/build.yml/badge.svg)](https://github.com/kunkundi/crossdesk-server/actions/workflows/build.yml)
[![Release](https://img.shields.io/github/v/release/kunkundi/crossdesk-server)](https://github.com/kunkundi/crossdesk-server/releases)
[![Docker Pulls](https://img.shields.io/docker/pulls/crossdesk/crossdesk-server)](https://hub.docker.com/r/crossdesk/crossdesk-server)
[![License: LGPL v3](https://img.shields.io/badge/license-LGPL--3.0-blue)](LICENSE)

[部署服务](#运行服务) · [连接客户端](#clients) · [管理后台](#admin) · [状态接口](#stats) · [维护与排查](#operations) · [源码构建](#build)

## 组件与能力

| 组件 | 职责 |
| --- | --- |
| CrossDesk Server | WebSocket 信令（经反向代理对外为 WSS）、设备身份与密码验证、在线状态、会话协调、临时 TURN 凭据 |
| Coturn | 在客户端无法直连时中继媒体与数据；由独立容器运行 |
| SQLite | 保存设备记录、在线状态及活动会话信息 |
| Web 管理后台 | 在线与日活指标、客户端与会话管理，设备数据查询 / 导出 / 清理 |

客户端优先尝试 P2P 直连，必要时通过 TURN 中继。当前 [Compose](compose.yaml) 和 [CI](.github/workflows/build.yml) 面向 **Linux amd64 / arm64**；发布镜像以 Ubuntu 22.04 为运行环境。

<a id="运行服务"></a>

## 快速部署

### 方式一：单文件运行（无需 Docker）

一键安装并注册为开机自启、自动保活的 systemd 服务（`--with-coturn` 同时安装 TURN 中继）：

```sh
curl -fsSL https://github.com/hor1zon777/crossdesk-server/releases/latest/download/install.sh \
  | sudo bash -s -- --external-ip <公网IP> --with-coturn
```

脚本连接不上 GitHub 时会自动改用国内镜像下载；如果连脚本都下载不了，在地址前加上镜像前缀：`https://ghfast.top/https://github.com/...`。

也可以手动安装：

从 [Release](https://github.com/hor1zon777/crossdesk-server/releases) 下载对应架构的 `crossdesk_server-linux-amd64` / `crossdesk_server-linux-arm64`，它是自包含的单个可执行文件（管理后台已内嵌，数据库首次启动自动生成；仅在 `CROSSDESK_TLS=1` 时才生成自签名证书）：

```sh
sudo install -m 755 crossdesk_server-linux-amd64 /usr/local/bin/crossdesk_server
sudo mkdir -p /etc/crossdesk
sudo crossdesk_server --init-config /etc/crossdesk/crossdesk.env   # 自动生成随机密钥
sudo vi /etc/crossdesk/crossdesk.env                               # 填写 EXTERNAL_IP；默认 CROSSDESK_TLS=0
sudo crossdesk_server --config /etc/crossdesk/crossdesk.env
```

默认 `CROSSDESK_TLS=0`，服务只监听明文 WS / HTTP，需要在前面放一个 HTTPS 反向代理，见[反向代理与客户端](#clients)；不想部署反代时可设置 `CROSSDESK_TLS=1` 启用内置 TLS。TURN 中继需另行运行 Coturn（发行版软件包或容器均可）。从零开始的分步说明见 [二进制部署教程](docs/BINARY_DEPLOYMENT.md)（含 systemd、Coturn、防火墙、升级与常见问题），全部参数见 [单文件部署指南](docs/DEPLOYMENT.md#single-binary)。

### 方式二：Docker Compose（含 Coturn）

准备安装了 Docker Engine 与 Compose 插件的 **Linux amd64 / arm64** 服务器，部署使用 host 网络。从**同一 [Release](https://github.com/kunkundi/crossdesk-server/releases)** 下载 `compose.yaml` 和 `env.example` 到独立部署目录，执行：

```sh
cp env.example .env
openssl rand -hex 32
openssl rand -hex 32
```

启动前编辑 `.env`：保留对应发布版本的固定镜像 tag，`EXTERNAL_IP` 填公网 IP，`INTERNAL_IP` 填 Coturn 能绑定的本机地址。将上面两次生成的不同密钥分别填入 `COTURN_AUTH_SECRET` 和 `COTURN_STATELESS_NONCE_SECRET`；也可以用 `docker run --rm --network host <镜像> --init-config > .env` 直接生成带随机密钥的 `.env`。源码仓库的文件名是 [`.env.example`](.env.example)，默认镜像为 `latest`，使用时需自行选择固定 tag。

按配置同时放通防火墙与云安全组：

| 默认端口 | 协议 | 服务 |
| --- | --- | --- |
| `443`（反向代理） | TCP | 对外的 WSS 信令、HTTPS 状态接口及后台 |
| `9099`（仅 `CROSSDESK_TLS=1` 时对外放通） | TCP | 信令端口；默认明文，只应让反向代理访问，不要暴露到公网 |
| `3478` | TCP / UDP | STUN / TURN |
| `50000`–`60000` | UDP | TURN 中继 |

在配置目录执行：

```sh
sudo docker compose config -q
sudo docker compose pull
sudo docker compose up -d --no-build
sudo docker compose ps
```

首次启动创建数据库（`CROSSDESK_TLS=1` 时同时生成证书），随后按下文配置**反向代理与客户端**。Compose 健康检查只确认密钥就绪（开启 TLS 时另需证书文件存在），仍需验证 HTTPS 与真实远控连接。Compose 默认端口为 `9099`，独立二进制默认端口为 `9090`。

> **从旧版升级：** 旧版始终启用内置 TLS，新版默认关闭。配置里没有 `CROSSDESK_TLS` 时按关闭处理：一键安装脚本升级会写入 `CROSSDESK_TLS=0` 并给出提示（要继续使用内置 TLS 请加 `--tls`）；**Docker Compose 用户**要保持原行为需在 `.env` 中添加 `CROSSDESK_TLS=1`。切换为明文后，需先部署好反向代理，否则原有客户端将无法连接。

[完整部署指南](docs/DEPLOYMENT.md) · [自定义 ICE / TURN 节点](docs/DEPLOYMENT.md#ice)

<a id="clients"></a>
<a id="证书与客户端连接"></a>

## 反向代理与客户端

默认（`CROSSDESK_TLS=0`）服务只提供明文 WS / HTTP，请用 nginx、Caddy 等在前面终结 TLS 并转发到信令端口，对外使用 `wss://域名` 与 `https://域名`。代理需要转发 WebSocket 升级，并带上 `X-Forwarded-For` / `X-Real-IP`，同时在 `CROSSDESK_TRUSTED_PROXIES`（默认 `127.0.0.1,::1`）中信任代理地址，服务端才能取得真实客户端 IP。信令端口只给代理访问，不要对公网放通。[nginx / Caddy 配置示例](docs/DEPLOYMENT.md#reverse-proxy)

桌面端打开 **设置 → 常规 → 自建服务配置**，填写反向代理的域名和端口（通常为 `443`），确认返回后勾选启用并**保存**；两端必须使用同一服务器，TURN 地址由服务端下发。代理使用公共受信任证书（如 Let's Encrypt）时，客户端无需导入任何根证书。Web 的 WSS 地址见 [Web 部署指南](https://github.com/kunkundi/crossdesk-web-client/blob/HEAD/docs/DEPLOYMENT.md#configuration)。

**内置 TLS 模式（`CROSSDESK_TLS=1`）：** 服务直接提供 WSS / HTTPS，首次启动自动生成只覆盖 `EXTERNAL_IP` 的自签名证书。将 `${CROSSDESK_DATA_DIR}/certs/api.crossdesk.cn_root.crt` 导入各客户端信任库，客户端填写 `EXTERNAL_IP` 与信令端口；使用域名时需提供匹配的证书链和私钥。修改 `.env` 的 IP 不会重新生成已有证书。

[反向代理、证书文件、各系统信任命令与客户端配置](docs/DEPLOYMENT.md#clients)

<a id="admin"></a>

## 后台管理

在 `.env` 中**同时设置** `ADMIN_USERNAME` 和 `ADMIN_PASSWORD`，执行 `sudo docker compose up -d --no-build` 重新创建容器，然后打开 `https://<反代域名>/admin`（`CROSSDESK_TLS=1` 时为 `https://<EXTERNAL_IP>:9099/admin`）。登录 Cookie 只在 HTTPS（`CROSSDESK_TLS=1`，或受信反向代理传入 `X-Forwarded-Proto: https`）下带 `Secure` 标志；明文 `http://IP:端口/admin` 也能登录，但密码与会话会以明文传输，仅建议在内网或调试时使用。

| 页面 | 用途 |
| --- | --- |
| 运行概览 | 电脑 / 移动端 / Web 在线数、控制端日活、活动会话、筛选与断开会话 |
| 数据管理 | 精确查询设备、导出 JSON 摘要、复核管理员密码后清理数据 |
| 关于 | 服务端版本、许可证和项目链接 |

统计口径、恢复逻辑、登录限制和数据操作范围见 [后台管理指南](docs/ADMIN.md)。断开远控会话不会让设备本身离线。

<a id="stats"></a>

## 检查服务状态

在服务器上可直接访问明文端口，从外部则通过反向代理的域名检查：

```sh
curl --fail http://127.0.0.1:9099/stats                  # 本机，直连信令端口
curl --fail https://crossdesk.example.com/stats          # 经反向代理
```

`CROSSDESK_TLS=1` 时改用 HTTPS 与本次部署的根证书；替换示例 IP，自定义数据目录时同步调整路径：

```sh
curl --fail --cacert /var/lib/crossdesk/certs/api.crossdesk.cn_root.crt \
  https://203.0.113.10:9099/stats
```

`/stats` 与 `/api/stats` 无需管理登录，提供汇总数据，不返回设备明细；[字段说明](docs/DEPLOYMENT.md#stats)。还需实际连接客户端，验证媒体与中继链路。

<a id="operations"></a>

## 日常维护

- 持久化数据与日志目录，默认 `/var/lib/crossdesk` 和 `/var/log/crossdesk`。应用日志写入文件，Compose 容器日志已关闭。
- 升级前备份 `.env`、`compose.yaml`、数据库（启用内置 TLS 时还有证书）。密码验证成功后会升级旧摘要，旧服务端无法验证升级后的记录，回滚需使用升级前备份。
- 按部署规模核对留存与容量。默认日志保留 185 天、离线设备 180 天后清理、信令连接上限 8,192；这些是配置默认值，不是吞吐保证。

[日志与升级](docs/OPERATIONS.md) · [认证、恢复、容量、留存与备份](docs/OPERATIONS.md#operations)

<a id="build"></a>

## 从源码构建

使用 Git、C++17 编译器与 Xmake；发布基线为 Ubuntu 22.04、amd64 / arm64。[构建指南](docs/DEPLOYMENT.md#build) 包含依赖安装、现有回归测试及镜像打包步骤；Dockerfile 用于打包已编译的二进制。

## 反馈与许可

[提交问题](https://github.com/kunkundi/crossdesk-server/issues)时请附上服务端 tag、两端客户端版本、部署方式及脱敏日志。CrossDesk Server 使用 [LGPL-3.0](LICENSE) 许可。
