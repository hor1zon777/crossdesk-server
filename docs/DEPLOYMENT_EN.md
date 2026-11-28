# Deployment and build guide

[Project overview](../README_EN.md) · [中文](DEPLOYMENT.md)

[Single binary](#single-binary) · [Docker deployment](#run-services) · [ICE endpoints](#ice) · [Reverse proxy](#reverse-proxy) · [Certificates and clients](#clients) · [Status API](#stats) · [Build](#build)

<a id="single-binary"></a>

## Single-binary deployment (no Docker)

> For a first deployment, follow the step-by-step [binary deployment tutorial](BINARY_DEPLOYMENT_EN.md); this section is a reference summary.

`crossdesk_server` is a self-contained executable. The admin dashboard is embedded. On first start it creates its data and log directories and initializes the database. Built-in TLS is **off** by default (`CROSSDESK_TLS=0`): the server listens on plain WS / HTTP and you terminate HTTPS in a [reverse proxy](#reverse-proxy). With `CROSSDESK_TLS=1` it also generates a self-signed certificate for `EXTERNAL_IP` on first start and serves WSS / HTTPS itself. No helper scripts, `openssl` command, or SQLite runtime library are needed. Release Linux binaries depend only on glibc (Ubuntu 22.04 / Debian 12 or newer run them directly).

### 1. Download and generate a configuration

Download the binary for your architecture (`crossdesk_server-linux-amd64` or `crossdesk_server-linux-arm64`) from [GitHub Releases](https://github.com/hor1zon777/crossdesk-server/releases):

```bash
curl -fLo crossdesk_server \
  https://github.com/hor1zon777/crossdesk-server/releases/latest/download/crossdesk_server-linux-amd64
sudo install -m 755 crossdesk_server /usr/local/bin/crossdesk_server

sudo mkdir -p /etc/crossdesk
sudo crossdesk_server --init-config /etc/crossdesk/crossdesk.env
```

`--init-config` writes a `0600` configuration file. It fills in random `COTURN_AUTH_SECRET`, `COTURN_STATELESS_NONCE_SECRET`, and admin `ADMIN_PASSWORD` values, writes the detected local address to `INTERNAL_IP`, and includes `CROSSDESK_TLS=0` and `CROSSDESK_TRUSTED_PROXIES=127.0.0.1,::1`. Edit the file, **set `EXTERNAL_IP` (the public IP)**, and check `INTERNAL_IP`. Without a file argument the template goes to stdout. Existing files are never overwritten.

### 2. Start

```bash
sudo crossdesk_server --config /etc/crossdesk/crossdesk.env
```

| Option | Description |
| --- | --- |
| `-c, --config <file>` | Load a dotenv-style configuration. Without it, the `CROSSDESK_CONFIG` environment variable and then `./crossdesk.env` are tried |
| `-p, --port <port>` | Signaling / HTTP port (plain WS / HTTP, or WSS / HTTPS with `CROSSDESK_TLS=1`); also `CROSSDESK_SERVER_PORT`. Defaults to `9090` (the generated template uses `9099`) |
| `--data-dir <dir>` | Database directory (and certificates when `CROSSDESK_TLS=1`); also `CROSSDESK_DATA_DIR`. Defaults to `/var/lib/crossdesk` |
| `--log-dir <dir>` | Log directory; also `CROSSDESK_LOG_DIR`. Defaults to `/var/log/crossdesk` |
| `--generate-certs <IP-or-host> <dir>` | Generate a new certificate set in a directory (for [rotation](#certificate-rotation), `CROSSDESK_TLS=1` only); never overwrites |
| `--init-config [file]` | Generate a configuration template with random secrets |

TLS and proxy settings are configuration variables rather than options:

| Variable | Purpose / default |
| --- | --- |
| `CROSSDESK_TLS` | `0` (default): plain WS / HTTP, with HTTPS provided by your reverse proxy. `1`: serve WSS / HTTPS and generate a self-signed certificate for `EXTERNAL_IP` on first start. Accepts `1/true/yes/on` and `0/false/no/off` (empty means off); any other value is a fatal startup error |
| `CROSSDESK_TRUSTED_PROXIES` | Reverse-proxy IPs or CIDRs, comma or space separated; defaults to `127.0.0.1,::1`. Empty trusts none. See [trusted proxies](#trusted-proxies) |

Precedence: command-line options > process environment > configuration file > defaults. Variables are identical to [`.env.example`](../.env.example), so the same file also works as the Compose `.env`. To run as an unprivileged user, point `--data-dir` / `--log-dir` at writable directories.

### 3. Run under systemd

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

Application logs are written to `CROSSDESK_LOG_DIR` and to the journal. `LimitNOFILE` bounds signaling connections. Without it, the server lowers `CROSSDESK_MAX_CONNECTIONS` to fit the descriptor limit and logs a warning.

### 4. TURN relay (Coturn)

Clients need a TURN relay when P2P fails. With a single-binary deployment you can use your distribution's Coturn: `sudo apt-get install -y coturn`, then write `/etc/turnserver.conf`. Its values must match `crossdesk.env`:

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

Clients only use `stun:` / `turn:` (UDP / TCP), so TLS / DTLS listeners are disabled and Coturn never reads the server private key. Then run `sudo systemctl enable coturn && sudo systemctl restart coturn`. You can also run only Coturn in Docker; see the `coturn` service in [compose.yaml](../compose.yaml).

See [below](#3-open-ports-and-start) for the firewall and security-group ports. Then set up your [reverse proxy](#reverse-proxy) (or, with `CROSSDESK_TLS=1`, distribute `${CROSSDESK_DATA_DIR}/certs/api.crossdesk.cn_root.crt`) and configure clients as described in [Certificates and client setup](#clients).

> **Upgrading an existing deployment:** `install.sh` writes `CROSSDESK_TLS=0` when the existing configuration has no such line and prints a warning; pass `--tls` to keep built-in TLS. If you manage the configuration yourself, add `CROSSDESK_TLS=1` to keep the old WSS / HTTPS behaviour; without it the server switches to plain WS / HTTP.

<a id="run-services"></a>

## Run services (Docker Compose)

### 1. Prepare the deployment files

Use a Linux server with **Docker Engine and the Compose plugin** installed, and confirm that `docker compose version` works. Compose uses host networking; `INTERNAL_IP` must be an address the host can bind.

Download **`compose.yaml`** and **`env.example`** from the same [GitHub Release](https://github.com/kunkundi/crossdesk-server/releases) into a dedicated deployment directory. Run there:

```bash
cp env.example .env
```

Alternatively, let the image generate a `.env` with random secrets. You still need to set `EXTERNAL_IP` and check `INTERNAL_IP`, because the address detected inside a container may be wrong:

```bash
sudo docker run --rm --network host crossdesk/crossdesk-server:<release-tag> --init-config > .env
```

The release's `env.example` pins the corresponding image tag. The source repository instead provides [`.env.example`](../.env.example), which uses `latest`; choose a fixed release tag when using that file. Run all subsequent Compose commands from the configuration directory.

### 2. Edit `.env`

Complete these values in a text editor and replace every example address. Public and private IPs usually differ on cloud hosts behind NAT. They can be identical when the public IP is assigned directly to the host's interface.

| Variable | Purpose / default |
| --- | --- |
| `CROSSDESK_IMAGE` | Fixed release tag matching the deployment files |
| `EXTERNAL_IP` | Public IP used for the default STUN / TURN endpoint; with `CROSSDESK_TLS=1` it is also the generated certificate's subject |
| `INTERNAL_IP` | Local interface IP used by Coturn for listening and relaying |
| `CROSSDESK_SERVER_PORT` | Shared signaling / HTTP port (plain WS / HTTP, or WSS / HTTPS with TLS on); Compose defaults to `9099` |
| `CROSSDESK_TLS` | `0` (default): plain WS / HTTP behind your own HTTPS [reverse proxy](#reverse-proxy). `1`: built-in WSS / HTTPS with a self-signed certificate. Old `.env` files without this line switch to plain mode, so add `CROSSDESK_TLS=1` when upgrading to keep the old behaviour |
| `CROSSDESK_TRUSTED_PROXIES` | Proxy IPs / CIDRs trusted for `X-Forwarded-For` / `X-Real-IP`; defaults to `127.0.0.1,::1`. Add the proxy's address or CIDR (for example `172.16.0.0/12` for a proxy in Docker) when it does not connect from loopback; see [trusted proxies](#trusted-proxies) |
| `COTURN_PORT` | STUN / TURN port; defaults to `3478` |
| `MIN_PORT` / `MAX_PORT` | TURN media port range; defaults to `50000`–`60000` |
| `COTURN_AUTH_SECRET` | Signing secret shared by signaling and Coturn; never enter it in clients |
| `COTURN_STATELESS_NONCE_SECRET` | Separately generated, persistent nonce secret |
| `CROSSDESK_DATA_DIR` | Host data directory (database, plus certificates when `CROSSDESK_TLS=1`); defaults to `/var/lib/crossdesk` |
| `CROSSDESK_LOG_DIR` | Host application-log directory; defaults to `/var/log/crossdesk` |

A `.env` generated by `--init-config` already contains both secrets. To fill them manually, run the following twice and use the two different outputs for the two secret fields above:

```bash
openssl rand -hex 32
openssl rand -hex 32
```

Optional `COTURN_PUBLIC_HOST` advertises a separate TURN hostname/IP; an empty value uses `EXTERNAL_IP`. `COTURN_CREDENTIAL_TTL_SECONDS` defaults to `3600` seconds, with a range of `60`–`86400`. `COTURN_LOG_LEVEL` defaults to `warning`, and `COTURN_MEMORY_LIMIT` to `512m`. See the [environment example](../.env.example) for all options.

The signaling server issues temporary TURN usernames/passwords during client login and session negotiation. Keep server shared secrets out of clients and Web pages. Check client compatibility when upgrading the server.

### 3. Open ports and start

Allow these ports through the host firewall and cloud security group:

| Port | Protocol | Purpose |
| --- | --- | --- |
| `443` on your reverse proxy | TCP | `wss://`, HTTPS status API, and admin dashboard (default, `CROSSDESK_TLS=0`) |
| `CROSSDESK_SERVER_PORT`, default `9099` | TCP | Signaling, status API, and admin dashboard: plain WS / HTTP by default, so keep it closed to the public and reachable only by the proxy; open it publicly only with `CROSSDESK_TLS=1` (WSS / HTTPS) |
| `COTURN_PORT`, default `3478` | TCP / UDP | STUN / TURN |
| `MIN_PORT`–`MAX_PORT`, default `50000`–`60000` | UDP | TURN media relay |

After saving `.env`, run:

```bash
sudo docker compose config -q
sudo docker compose pull
sudo docker compose up -d --no-build
sudo docker compose ps
```

`crossdesk_server` creates its database on first startup (and, with `CROSSDESK_TLS=1`, its certificate). The Compose health check only requires the key/certificate files when `CROSSDESK_TLS=1`. The Coturn container no longer mounts certificates and runs with `--no-tls --no-dtls`, the same as the binary install; clients only use `turn:` over UDP / TCP. Also verify the status API below and an actual client connection.

All connection examples below use the Compose default, **9099**. If you change it, update subsequent URLs and client settings as well. Running the binary directly without a port argument defaults to **9090**.

<a id="ice"></a>

### Session ICE endpoints

By default, signaling advertises STUN and UDP / TCP TURN endpoints using `COTURN_PUBLIC_HOST` (or `EXTERNAL_IP`) and `COTURN_PORT`. To supply a complete custom list, set `CROSSDESK_ICE_SERVERS` in `.env`. This **replaces**, rather than appends to, the default list. For example:

```dotenv
CROSSDESK_ICE_SERVERS='[{"urls":["stun:203.0.113.10:3478"]},{"urls":["turn:203.0.113.10:3478?transport=udp","turn:203.0.113.10:3478?transport=tcp"]}]'
```

Replace the documentation IP with your own endpoint. A TURN entry uses `COTURN_AUTH_SECRET` unless it supplies its own `shared_secret`, which must match that TURN service. Keep those secrets on the server. An unset or blank variable selects the default list; `[]` explicitly advertises no STUN / TURN servers and permits host candidates only.

The current parser accepts `stun:` and `turn:` URLs. TURN supports UDP / TCP; STUN URLs do not accept a `transport` parameter. `turns:` is not supported by the current native ICE path. It allows up to 16 entries, 32 URLs overall, and 8 distinct endpoints of each STUN / TURN kind. Invalid configuration prevents startup. See [the configuration issuer](../src/ice_server_config_issuer.cpp) for validation rules.

Clients advertising `ice_config_version: 1` receive a complete, expiring session configuration; its endpoints replace their local ICE list. The server also provides legacy temporary TURN credentials for compatible older clients. Configure backup STUN / TURN servers here so native and Web clients receive the same list. Recreate the signaling container after changing `.env`; changing endpoints does not migrate an already established media path.

<a id="reverse-proxy"></a>

## Reverse proxy (HTTPS / WSS)

With the default `CROSSDESK_TLS=0` the server speaks plain WS / HTTP. Put an HTTPS reverse proxy in front to provide `wss://` signaling and `https://` for the admin dashboard and status API; clients then connect to the proxy's domain (usually port 443). The proxy must pass WebSocket upgrades and ordinary HTTP (`/admin`, `/api/stats`) through to the server's plain port, and should keep idle WebSocket connections open for a long time.

nginx (replace the domain, certificate paths, and `9099` with your `CROSSDESK_SERVER_PORT`):

```nginx
# http {} context (for example /etc/nginx/conf.d/crossdesk.conf)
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
        proxy_set_header Host $host;
        proxy_set_header Upgrade $http_upgrade;
        proxy_set_header Connection $connection_upgrade;
        proxy_set_header X-Real-IP $remote_addr;
        proxy_set_header X-Forwarded-For $proxy_add_x_forwarded_for;
        proxy_set_header X-Forwarded-Proto $scheme;
        # Keep idle WebSocket connections open
        proxy_read_timeout 3600s;
        proxy_send_timeout 3600s;
    }
}
```

Caddy obtains certificates automatically and handles WebSocket upgrades and forwarding headers by default:

```caddyfile
crossdesk.example.com {
    reverse_proxy 127.0.0.1:9099
}
```

Notes:

- **Keep the plain port private.** The server's own port carries unencrypted traffic. Open only `443` (the proxy) to the internet, and block `CROSSDESK_SERVER_PORT` in the firewall and cloud security group; a proxy on the same host reaches it over `127.0.0.1`.
- **Admin dashboard.** Prefer `https://<proxy domain>/admin` (or `https://<EXTERNAL_IP>:<port>/admin` with `CROSSDESK_TLS=1`). The session cookie gets the `Secure` flag only over HTTPS (`CROSSDESK_TLS=1`, or a trusted reverse proxy sending `X-Forwarded-Proto: https`); plain `http://ip:port/admin` also works, but the password and session travel unencrypted, so use it only on a private network or for debugging.
- **TURN is separate.** The proxy only carries signaling and HTTP; STUN / TURN (`3478`, `50000`–`60000/UDP`) still connect directly to Coturn.

<a id="trusted-proxies"></a>

### Trusted proxies and client IPs

Rate limiting, login risk control, and logs need the real client IP. By default the server uses the TCP peer address. For connections whose TCP peer is listed in `CROSSDESK_TRUSTED_PROXIES` (comma or space separated IPs or CIDRs, default `127.0.0.1,::1`; empty trusts none), the client IP is taken from `X-Forwarded-For`, walking right to left and skipping trusted proxies, or from `X-Real-IP` when that header is absent. Headers from any other peer are ignored.

- If the proxy runs in Docker or on another host, add its address or CIDR, for example `CROSSDESK_TRUSTED_PROXIES=127.0.0.1,::1,172.16.0.0/12`. Otherwise every client appears as the proxy's address and shares one rate-limit budget.
- Connections from trusted proxies are exempt from the per-source handshake admission limit (`CROSSDESK_HANDSHAKE_SOURCE_*`) because many clients share the proxy's address; the global limits still apply.
- Only list proxies you control, and make sure they overwrite or append `X-Forwarded-For` as in the example above.

<a id="clients"></a>

## Certificates and client setup

**With the default `CROSSDESK_TLS=0`**, configure clients to use the reverse proxy's domain and port (typically `443`). If the proxy uses a publicly trusted certificate such as Let's Encrypt, clients need no custom root certificate and you can skip the certificate sections below. The remainder of this section (certificate files, root import, rotation) applies to **`CROSSDESK_TLS=1`**.

### Trust your server's certificate (`CROSSDESK_TLS=1`)

Default files are stored under `${CROSSDESK_DATA_DIR}/certs/`:

| File | Purpose |
| --- | --- |
| `api.crossdesk.cn_root.crt` | Root certificate distributed to clients |
| `api.crossdesk.cn_bundle.crt` | Server certificate chain |
| `api.crossdesk.cn.key` | Server private key, retained on the server |

These are **filenames expected by the program**; your server does not need the `api.crossdesk.cn` domain. The server generates the certificate on first start and includes only `EXTERNAL_IP` as a subject alternative name (an IP address SAN for IPs, a DNS SAN for hostnames). Use that address in clients. For a custom domain, supply a valid certificate chain covering that domain and its private key at the `bundle.crt` and `.key` paths listed above.

Existing certificates are reused across binary / image upgrades and IP changes in the configuration. A certificate issued by a system-trusted CA usually needs no separate root import.

Copy your deployment's `api.crossdesk.cn_root.crt` to each client and import it into the system trust store:

```powershell
# Windows: administrator PowerShell; substitute the actual file path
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

After manually installing the root certificate profile on an iPhone or iPad, open **Settings → General → About → Certificate Trust Settings** and enable full trust for that root.

<a id="certificate-rotation"></a>

### Replace certificates issued by the old generator (`CROSSDESK_TLS=1`)

Applies only when built-in TLS is on. The old generator issued server certificates valid for 3650 days. iOS rejects them even when the device trusts the root. Run `openssl x509 -in api.crossdesk.cn_bundle.crt -noout -dates` to check the server certificate's validity dates. The current version issues server certificates valid for 825 days. Schedule replacement before expiry.

1. On the server, run `crossdesk_server --generate-certs <EXTERNAL_IP> <absolute-path-to-new-empty-directory>`, substituting the actual IP and directory. With Docker, run `sudo docker run --rm -v <new-dir>:/out crossdesk/crossdesk-server:<release-tag> --generate-certs <EXTERNAL_IP> /out`. Each run creates a new root and server certificate and never overwrites existing files.
2. Distribute the new directory's `api.crossdesk.cn_root.crt` to all clients and enable trust for it. Keep the old root trusted until the switch is complete.
3. Stop the service (`sudo docker compose down` for Compose, `sudo systemctl stop crossdesk-server` for systemd). Move `${CROSSDESK_DATA_DIR}/certs` to a backup location, put the new directory at the original `certs` path, then start the service again.
4. Reconnect using the configured IP. Once all clients connect, remove trust for the old root. To roll back, stop the services, restore the saved certificate directory, and start the services again.

### Configure the controller and host

1. In the desktop client, open **Settings → General → Self-Hosted Config**.
2. Enter the server IP/hostname and signaling port, then confirm: the reverse proxy's domain and `443` by default, or `EXTERNAL_IP` and the server port (for example `9099`) with `CROSSDESK_TLS=1`. The address field takes no URL scheme, path, or port. Current clients receive TURN endpoints from the server; there is no separate TURN-port field.
3. Enable **Self-Hosted Config** and click **Save** in the parent settings window. Configure both clients to use the same server.
4. With built-in TLS, trust the certificate first (not needed for a publicly trusted proxy certificate); then reconnect the clients and wait for a server connection. Use the host's currently displayed ID and password.

The desktop client uses the **system trust store** and has no certificate-file picker in this dialog. Recheck the device ID after switching servers. Current desktop builds enable SRTP automatically for browser interoperability.

- **Web:** set `window.CROSSDESK_CONFIG.signalingUrl` before loading the main script. Follow the [Web deployment guide](https://github.com/kunkundi/crossdesk-web-client/blob/HEAD/docs/DEPLOYMENT_EN.md#configuration); the endpoint is the proxy's `wss://` URL by default, and with built-in TLS the browser must also trust the WSS certificate. Session ICE endpoints come from the server.
- **Native mobile clients:** configure the same signaling host and port in the app's server settings. Certificate handling depends on the platform; a system-trusted CA certificate (for example on the reverse proxy) is recommended, particularly on Android. See the [iOS](https://github.com/kunkundi/crossdesk/tree/HEAD/apps/ios) and [Android](https://github.com/kunkundi/crossdesk/tree/HEAD/apps/android) app guides for platform-specific setup.

<a id="stats"></a>

## Status API

`GET /stats` and `GET /api/stats` share the signaling port (and the reverse proxy's HTTPS endpoint), return aggregate statistics, allow cross-origin reads, and **do not require admin login**. Through the reverse proxy, or directly on the server's plain port when `CROSSDESK_TLS=0`:

```bash
curl --fail https://your-domain.example.com/stats
curl --fail http://127.0.0.1:9099/stats
```

With `CROSSDESK_TLS=1`, replace the example IP and adjust the root-certificate path if you changed the data directory:

```bash
curl --fail --cacert /var/lib/crossdesk/certs/api.crossdesk.cn_root.crt \
  https://203.0.113.10:9099/stats
```

With `CROSSDESK_TLS=1` and a domain with a trusted CA certificate:

```bash
curl --fail https://your-domain.example.com:9099/stats
```

| Field | Meaning |
| --- | --- |
| `online_device_count` | Total online native devices (PC + mobile), excluding `web-*`, `cli-*` and `C-*` |
| `online_pc_client_count` | Online PC clients, including native devices that have not reported a platform |
| `online_mobile_client_count` | Online iOS / Android clients, identified by their reported platform and excluding `web-*`, `cli-*` and `C-*` |
| `online_web_client_count` | Online `web-*` clients |
| `online_cli_client_count` | Online `cli-*` controllers |
| `active_connection_count` | Active remote-control connections, counted separately for each host–guest pair |
| `online_duration_seconds` | Sum of the current online periods of online devices |

Cumulative online, controlling, and controlled durations are no longer collected or returned. Legacy database columns remain unused for compatibility; new databases omit them. Current online and remote-session durations remain available.

Durations are in seconds. Detailed admin APIs use `/api/admin/*` and require admin login; the public status API does not return device details.

<a id="build"></a>

## Build from source

CI builds on **Ubuntu 22.04, amd64 / arm64**. Install Git, a C++17 toolchain, and [Xmake](https://xmake.io/guide/quick-start.html). Xmake downloads the C++ dependencies. These Linux dependency commands match the CI baseline:

```bash
sudo apt-get update
sudo apt-get install -y ca-certificates git curl unzip build-essential

git clone https://github.com/kunkundi/crossdesk-server.git
cd crossdesk-server
xmake f -c -m release -y
xmake b -vy crossdesk_server
```

Ensure `xmake --version` works before the first build. See [xmake.lua](../xmake.lua) for other platform configurations; the current release workflow provides only Linux binaries and images. The build embeds the admin assets from `src/admin/web` into the binary; on Linux it statically links the C++ runtime, OpenSSL, and SQLite, so the result depends only on glibc. Select Debug with `xmake f -m debug`; `xmake r -d crossdesk_server` runs through a debugger.

Single-binary startup regression tests (config parsing, certificate generation, directory setup):

```bash
xmake b bootstrap_test
xmake r bootstrap_test
```

Credential queue regression and legacy WSS integration tests require Python 3, `websockets>=15` and the `openssl` command:

```bash
xmake b credential_queue_test credential_server_fixture
xmake r credential_queue_test
# Substitute the fixture path for your platform, architecture and build mode.
python3 tests/credential_server_integration.py \
  --fixture build/linux/x86_64/release/credential_server_fixture --clients 2100
```

The test creates isolated certificates and databases in a temporary directory. It checks source waits beyond 15 seconds, disconnect cancellation, expiry, burst login and another burst after restart. Every login performs real Argon2id verification with no client login retry. TCP/TLS handshake concurrency is capped at 64 to avoid overflowing the local listen queue first. The burst case raises the loopback source quota; separate cases enforce source limits. Results do not imply default admission of 2100 devices behind one IP or production-machine performance.

### Build a local runtime image

The Dockerfile **packages a single already compiled Linux binary**; the image no longer contains startup scripts. Complete a Release build on Ubuntu 22.04 with the same architecture as the target image, then run from the repository root:

```bash
# amd64; replace x86_64 with arm64 for an arm64 build
install -Dm755 build/linux/x86_64/release/crossdesk_server dist/crossdesk_server
sudo docker build -f docker/dockerfile -t crossdesk-server:local .
```

Copy `.env.example` to `.env` in the repository root, complete the deployment settings above, and set `CROSSDESK_IMAGE=crossdesk-server:local`. Then run:

```bash
sudo docker compose config -q
sudo docker compose pull coturn
sudo docker compose up -d --no-build
```

Without Docker, run the build output directly; see [single-binary deployment](#single-binary).

### CI test image

Successful default-branch builds publish the multi-architecture `crossdesk/crossdesk-server:test` tag, which changes with subsequent builds. Test deployments can set `CROSSDESK_IMAGE=crossdesk/crossdesk-server:test` in `.env` and use the pull/start commands above. Use fixed release tags for production. See the [CI workflow](../.github/workflows/build.yml) for artifacts and image publishing.
