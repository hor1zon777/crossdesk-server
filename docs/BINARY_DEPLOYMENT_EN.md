# Binary deployment tutorial

[Project overview](../README_EN.md) · [Deployment and build guide](DEPLOYMENT_EN.md) · [中文](BINARY_DEPLOYMENT.md)

This tutorial starts from a fresh Linux server. It deploys CrossDesk Server from the single `crossdesk_server` executable without Docker, and uses the distribution's Coturn package for TURN relaying. It takes about 15 minutes.

[One-click install](#one-click) · [Prepare](#prepare) · [Install](#install) · [Configure](#configure) · [Trial run](#trial) · [systemd](#systemd) · [Coturn](#coturn) · [Firewall](#firewall) · [Reverse proxy](#reverse-proxy) · [Verify](#verify) · [Clients](#clients) · [Maintenance](#maintenance) · [Migrate from Docker](#migrate) · [FAQ](#faq)

<a id="one-click"></a>

## One-click install (recommended)

[`scripts/install.sh`](../scripts/install.sh) automates steps 1–6 of this tutorial. It downloads and verifies the binary, creates the service user, generates the configuration, and registers a systemd service (starts on boot, restarts 3 seconds after any exit, no restart limit). It can also install Coturn and open the host firewall.

```bash
curl -fsSL https://github.com/hor1zon777/crossdesk-server/releases/latest/download/install.sh \
  | sudo bash -s -- --external-ip 203.0.113.10 --with-coturn --open-firewall
```

Replace `203.0.113.10` with the server's public IP. Without `--external-ip`, the script asks in an interactive terminal and auto-detects otherwise. It finishes by printing the signaling address and admin login (plus the root certificate path when TLS is on). By default built-in TLS is **off**: set up a [reverse proxy](#reverse-proxy) for HTTPS, open `443` for it, then configure clients as in [step 8](#clients) and open the ports in your cloud security group.

| Option | Description |
| --- | --- |
| `--external-ip <IP-or-host>` | Public address clients connect to |
| `--internal-ip <IP>` | Local address Coturn binds; auto-detected by default |
| `--port <port>` | Signaling port, `9099` by default |
| `--tls` | Write `CROSSDESK_TLS=1`: the server serves WSS / HTTPS itself with a generated self-signed certificate |
| `--no-tls` | Write `CROSSDESK_TLS=0` (the default for new installs): plain WS / HTTP behind your own HTTPS reverse proxy |
| `--with-coturn` | Install and configure Coturn, also kept alive |
| `--open-firewall` | Open ports in an active ufw / firewalld. With TLS off the signaling port is **not** opened (only your proxy should reach it); open `443` for the proxy yourself |
| `--version <tag>` | Install a specific version |
| `--binary <file>` | Offline install from a local binary |
| `--mirror <URL>` | Download only through the given GitHub mirror (repeatable) |
| `--no-mirror` | Never use mirrors; GitHub only |
| `--base-url <URL>` | Custom full download directory (self-hosted file server) |
| `-y, --yes` | Non-interactive mode |
| `--uninstall` / `--purge` | Remove the service; `--purge` also deletes configuration, data, and the service user |

- **Upgrades**: rerun the same command. Existing configuration and data are kept; the old binary is saved as `crossdesk_server.bak`. Back up data first as in [step 9](#maintenance). Built-in TLS is now off by default: if the existing configuration has no `CROSSDESK_TLS` line (an install from before this option existed), the script writes `CROSSDESK_TLS=0` and prints a warning, so set up the reverse proxy first; pass `--tls` to keep the old WSS / HTTPS behaviour and client certificates.
- **Verification**: releases include `SHA256SUMS`; the script verifies the download and aborts on mismatch.
- **Restricted networks (e.g. mainland China)**: the script tries GitHub first. If GitHub is unreachable or a download stalls (below 1 KB/s for 20 seconds), it falls back to the built-in mirrors `ghfast.top`, `gh-proxy.com`, and `gh-proxy.org`. The binary and `SHA256SUMS` are fetched from different sources where possible, so a single tampering mirror is detected. If the script itself cannot be downloaded, fetch it through a mirror:

  ```bash
  curl -fsSL https://ghfast.top/https://github.com/hor1zon777/crossdesk-server/releases/latest/download/install.sh \
    | sudo bash -s -- --external-ip 203.0.113.10 --with-coturn
  ```

  Public mirror availability changes over time. If all built-in mirrors fail, pass `--mirror <URL>` or set `CROSSDESK_GITHUB_MIRRORS` (space-separated).
- **Note**: the script overwrites the `crossdesk-server.service` it manages. With `--with-coturn` it also overwrites the Coturn configuration (the original is first saved as `turnserver.conf.bak.<timestamp>`).
- **More cautious**: download and read the script before running it: `curl -fsSLO .../install.sh && less install.sh && sudo bash install.sh --help`.

Read on to learn what each step does or to deploy manually.

<a id="prepare"></a>

## 0. Prerequisites

| Item | Requirement |
| --- | --- |
| OS | Linux **amd64 or arm64** with glibc ≥ 2.35 (Ubuntu 22.04+, Debian 12+, etc.) |
| Access | `sudo` |
| Network | A public IP (or hostname) reachable by clients |
| Ports | `443/TCP` (your HTTPS reverse proxy; or `9099/TCP` signaling directly with `CROSSDESK_TLS=1`), `3478/TCP+UDP` (STUN/TURN), `50000–60000/UDP` (TURN relay) |

Check the architecture and glibc version:

```bash
uname -m          # x86_64 means amd64, aarch64 means arm64
ldd --version | head -n 1
```

Note two addresses for later:

- **Public IP (`EXTERNAL_IP`)**: the address clients connect to. Cloud consoles show it, or run `curl -4 https://ifconfig.me` on the server (this contacts an external service).
- **Private IP (`INTERNAL_IP`)**: the address on the server's interface; see `ip -4 addr`. Both are the same when the public IP is assigned directly to the interface.

<a id="install"></a>

## 1. Download and install the binary

Download the file for your architecture from [GitHub Releases](https://github.com/hor1zon777/crossdesk-server/releases). The commands below pick the latest release based on `uname -m`:

```bash
case "$(uname -m)" in
  x86_64)  ARCH=amd64 ;;
  aarch64) ARCH=arm64 ;;
  *) echo "Unsupported architecture: $(uname -m)"; exit 1 ;;
esac
curl -fLo crossdesk_server \
  "https://github.com/hor1zon777/crossdesk-server/releases/latest/download/crossdesk_server-linux-${ARCH}"
sudo install -m 755 crossdesk_server /usr/local/bin/crossdesk_server
crossdesk_server --version
```

For production, replace `latest` with a fixed version such as `releases/download/v1.2.0/crossdesk_server-linux-amd64` so rollbacks and troubleshooting are predictable.

`crossdesk_server` is self-contained: the admin dashboard is embedded, certificates (only with `CROSSDESK_TLS=1`) are generated by the program itself, and the C++ runtime, OpenSSL, and SQLite are statically linked. Nothing else needs to be installed.

<a id="configure"></a>

## 2. Create a service user and configuration

Run the service as a dedicated non-root user. The signaling port is above 1024, so root is not needed:

```bash
sudo useradd --system --home-dir /var/lib/crossdesk --shell /usr/sbin/nologin crossdesk
sudo install -d -o crossdesk -g crossdesk -m 750 /var/lib/crossdesk /var/log/crossdesk
sudo install -d -m 755 /etc/crossdesk
```

Generate the configuration. The program fills in random TURN secrets and an admin password, and writes the detected local address to `INTERNAL_IP`:

```bash
sudo crossdesk_server --init-config /etc/crossdesk/crossdesk.env
sudo chown root:crossdesk /etc/crossdesk/crossdesk.env
sudo chmod 640 /etc/crossdesk/crossdesk.env
```

Edit it:

```bash
sudo vi /etc/crossdesk/crossdesk.env
```

Check at least these values:

| Variable | What to set |
| --- | --- |
| `EXTERNAL_IP` | **Required.** The public IP from step 0. A hostname also works. With TLS off it is only used for the default STUN / TURN address; with `CROSSDESK_TLS=1` the generated certificate covers it |
| `INTERNAL_IP` | Auto-detected; compare with `ip -4 addr` |
| `CROSSDESK_SERVER_PORT` | Signaling port, `9099` by default (plain WS / HTTP unless `CROSSDESK_TLS=1`) |
| `CROSSDESK_TLS` | `0` (default): plain WS / HTTP; terminate HTTPS in a [reverse proxy](#reverse-proxy). `1`: serve WSS / HTTPS with a self-signed certificate generated for `EXTERNAL_IP`. Accepts `1/true/yes/on` and `0/false/no/off`; anything else fails startup |
| `CROSSDESK_TRUSTED_PROXIES` | Proxy IPs / CIDRs trusted for `X-Forwarded-For` / `X-Real-IP`, default `127.0.0.1,::1`. Add your proxy's address if it is not on loopback; see [trusted proxies](DEPLOYMENT_EN.md#trusted-proxies) |
| `ADMIN_USERNAME` / `ADMIN_PASSWORD` | Admin dashboard login; the password is random. Clear both to disable the dashboard |
| `COTURN_AUTH_SECRET` | Random; copy it **verbatim** into the Coturn configuration in step 5 |

See [`.env.example`](../.env.example) for all other options and defaults. The file contains secrets; never commit it or send it to clients.

<a id="trial"></a>

## 3. Trial run in the foreground

Run once in the foreground to validate the configuration:

```bash
sudo -u crossdesk crossdesk_server --config /etc/crossdesk/crossdesk.env
```

With the default `CROSSDESK_TLS=0` it starts within a moment and no certificates are created. With `CROSSDESK_TLS=1` the first start generates RSA certificates and takes a few seconds. Output like this means it started (the `Generated self-signed certificates` line appears only with `CROSSDESK_TLS=1`):

```text
CrossDesk Server v1.2.0 starting: config=/etc/crossdesk/crossdesk.env data_dir=/var/lib/crossdesk log_dir=/var/log/crossdesk
Generated self-signed certificates for EXTERNAL_IP; distribute /var/lib/crossdesk/certs/api.crossdesk.cn_root.crt to clients
Starting CrossDesk Signaling Server on port 9099, ...
```

Press `Ctrl+C` to stop. This file now exists:

```text
/var/lib/crossdesk/db/crossdesk-server.db              # database
```

With `CROSSDESK_TLS=1` these files also exist (with TLS off the `certs` directory is not created):

```text
/var/lib/crossdesk/certs/api.crossdesk.cn_root.crt     # root certificate for clients
/var/lib/crossdesk/certs/api.crossdesk.cn_bundle.crt   # server certificate chain
/var/lib/crossdesk/certs/api.crossdesk.cn.key          # server private key (0600)
```

If startup fails, see the [FAQ](#faq).

<a id="systemd"></a>

## 4. Run under systemd

Create `/etc/systemd/system/crossdesk-server.service`:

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
# Signaling connections are bounded by the file-descriptor limit
LimitNOFILE=32768

# Hardening: only the data and log directories are writable
NoNewPrivileges=true
ProtectSystem=strict
ProtectHome=true
PrivateTmp=true
ReadWritePaths=/var/lib/crossdesk /var/log/crossdesk

[Install]
WantedBy=multi-user.target
```

Enable and start it:

```bash
sudo systemctl daemon-reload
sudo systemctl enable --now crossdesk-server
sudo systemctl status crossdesk-server
```

Logs go to `/var/log/crossdesk/crossdesk-server_YYYY-MM-DD.log` and to the systemd journal:

```bash
sudo journalctl -u crossdesk-server -f
```

If you change the data or log directory, update both the configuration file and `ReadWritePaths`.

<a id="coturn"></a>

## 5. Install Coturn (TURN relay)

Clients prefer direct P2P. Behind symmetric NAT and similar networks they need a TURN relay for media. Install Coturn:

```bash
sudo apt-get update
sudo apt-get install -y coturn
```

Replace `/etc/turnserver.conf` with the following, substituting the bracketed values with the **exact same** values from `crossdesk.env`:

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

- `static-auth-secret` must equal `COTURN_AUTH_SECRET`; otherwise the temporary TURN credentials issued to clients are rejected.
- If you changed `COTURN_PORT`, `MIN_PORT`, `MAX_PORT`, or `COTURN_REALM`, update the matching lines.
- Clients only use `stun:` / `turn:` (UDP / TCP), so TLS / DTLS listeners are disabled and Coturn never reads the server private key.

The file contains a secret. Restrict it, then start Coturn:

```bash
sudo chown root:turnserver /etc/turnserver.conf
sudo chmod 640 /etc/turnserver.conf
sudo systemctl enable coturn
sudo systemctl restart coturn
sudo systemctl status coturn
```

Some older distribution packages do not start Coturn by default. If it is not running, uncomment `TURNSERVER_ENABLED=1` in `/etc/default/coturn` and restart it.

<a id="firewall"></a>

## 6. Open ports

Open these in **both** the host firewall and your cloud provider's security group:

| Port | Protocol | Purpose |
| --- | --- | --- |
| `443` | TCP | Your reverse proxy: `wss://` signaling, HTTPS status API, admin dashboard (default, `CROSSDESK_TLS=0`) |
| `9099` | TCP | Signaling / status API / admin directly. Plain WS / HTTP by default, so **do not** open it to the internet unless `CROSSDESK_TLS=1` (WSS / HTTPS) |
| `3478` | TCP + UDP | STUN / TURN |
| `50000–60000` | UDP | TURN relay media |

With ufw (for built-in TLS, `CROSSDESK_TLS=1`, replace `443/tcp` with the signaling port, for example `9099/tcp`):

```bash
sudo ufw allow 443/tcp
sudo ufw allow 3478
sudo ufw allow 50000:60000/udp
```

With firewalld:

```bash
sudo firewall-cmd --permanent --add-port=443/tcp
sudo firewall-cmd --permanent --add-port=3478/tcp --add-port=3478/udp
sudo firewall-cmd --permanent --add-port=50000-60000/udp
sudo firewall-cmd --reload
```

<a id="reverse-proxy"></a>

## Reverse proxy (HTTPS)

Skip this section if you set `CROSSDESK_TLS=1`. With the default `CROSSDESK_TLS=0` the server speaks plain WS / HTTP on its signaling port, so install a reverse proxy (nginx, Caddy, ...) that terminates HTTPS and forwards both WebSocket and normal HTTP (`/admin`, `/api/stats`). The proxy needs a publicly trusted certificate for its domain (for example from Let's Encrypt); clients then use that domain on port `443` and need no custom root certificate.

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

Caddy (automatic certificates; WebSocket upgrades work out of the box):

```caddyfile
crossdesk.example.com {
    reverse_proxy 127.0.0.1:9099
}
```

- **Trusted proxies**: for a proxy on the same host (connecting from `127.0.0.1` / `::1`) the default `CROSSDESK_TRUSTED_PROXIES` already works, and the real client IP is read from `X-Forwarded-For` / `X-Real-IP` for rate limiting, risk control, and logs. If the proxy is on another host or in Docker, add its address or CIDR (for example `172.16.0.0/12`); see [trusted proxies](DEPLOYMENT_EN.md#trusted-proxies). Trusted-proxy connections are exempt from the per-source handshake limit; global limits still apply.
- **Keep the plain port private**: only `443` should be reachable from the internet. If the proxy runs on the same host, the signaling port can stay closed to everything else.
- **Admin dashboard**: use `https://<proxy domain>/admin`. The session cookie gets the `Secure` flag only over HTTPS (`CROSSDESK_TLS=1`, or a trusted reverse proxy sending `X-Forwarded-Proto: https`); plain `http://ip:port/admin` also works, but the password and session travel unencrypted, so use it only on a private network or for debugging.

<a id="verify"></a>

## 7. Verify the service

With the default `CROSSDESK_TLS=0`, check the status API on the server over the plain port, then through the proxy (also from **another machine**, to confirm `443` is open):

```bash
curl --fail http://127.0.0.1:9099/stats
curl --fail https://crossdesk.example.com/stats   # replace with your proxy domain
```

JSON such as `{"active_connection_count":0, ...}` means it works. The admin dashboard is at `https://<proxy domain>/admin`; the login is `ADMIN_USERNAME` / `ADMIN_PASSWORD` from the configuration file.

**With `CROSSDESK_TLS=1`**, check the HTTPS status API on the server. The certificate is valid only for `EXTERNAL_IP`; `--connect-to` makes curl verify against the public address while actually connecting to localhost, avoiding NAT hairpin issues on cloud hosts:

```bash
EXTERNAL_IP=203.0.113.10   # replace with the actual public IP
curl --fail --cacert /var/lib/crossdesk/certs/api.crossdesk.cn_root.crt \
  --connect-to "${EXTERNAL_IP}:9099:127.0.0.1:9099" \
  "https://${EXTERNAL_IP}:9099/stats"
```

JSON such as `{"active_connection_count":0, ...}` means it works. Then open `https://<EXTERNAL_IP>:9099/stats` from **another machine** to confirm the security group is open (a browser warns about an untrusted certificate until the root is imported; that is expected). The admin dashboard is then at `https://<EXTERNAL_IP>:9099/admin`.

Confirm both services are listening:

```bash
sudo ss -lntup | grep -E ':(9099|3478)\b'
```

<a id="clients"></a>

## 8. Configure clients

1. With `CROSSDESK_TLS=1` only: copy `/var/lib/crossdesk/certs/api.crossdesk.cn_root.crt` from the server to each client and import it into the system trust store. See [Certificates and client setup](DEPLOYMENT_EN.md#clients) for per-platform commands. With the default reverse proxy and a publicly trusted certificate (such as Let's Encrypt), no import is needed.
2. In the desktop client, open **Settings → General → Self-Hosted Config**, enter the proxy's domain and port `443` (or `EXTERNAL_IP` and signaling port `9099` with `CROSSDESK_TLS=1`), enable it, and **save**. Controller and host must use the same server.
3. TURN addresses and temporary credentials are issued by the server; clients never need TURN settings or secrets.

Finally, start a real remote-control session between two clients to confirm everything works.

<a id="maintenance"></a>

## 9. Maintenance

### Backups

Only the configuration file and data directory need backing up:

```bash
sudo systemctl stop crossdesk-server
sudo tar czf crossdesk-backup-$(date +%F).tar.gz /etc/crossdesk /var/lib/crossdesk
sudo systemctl start crossdesk-server
```

The database uses WAL mode; stopping the service first gives a consistent snapshot.

### Upgrades

Back up first. If you manage the configuration yourself and relied on the built-in WSS / HTTPS, add `CROSSDESK_TLS=1` before upgrading to a version where TLS is off by default (with `install.sh`, pass `--tls`). A new version may upgrade password digests in the database, which older versions cannot read, so **rolling back requires restoring the pre-upgrade data directory as well**.

```bash
curl -fLo crossdesk_server.new \
  "https://github.com/hor1zon777/crossdesk-server/releases/download/<new-tag>/crossdesk_server-linux-${ARCH}"
chmod +x crossdesk_server.new && ./crossdesk_server.new --version
sudo install -m 755 crossdesk_server.new /usr/local/bin/crossdesk_server
sudo systemctl restart crossdesk-server
```

Read the release notes and check client compatibility before upgrading.

### Certificate rotation (`CROSSDESK_TLS=1` only)

With built-in TLS, generated server certificates are valid for 825 days. Before expiry, generate a new set and swap it in:

```bash
sudo crossdesk_server --generate-certs <EXTERNAL_IP> /var/lib/crossdesk/certs.new
# Distribute certs.new/api.crossdesk.cn_root.crt to all clients and trust it first
sudo systemctl stop crossdesk-server
sudo mv /var/lib/crossdesk/certs /var/lib/crossdesk/certs.old
sudo mv /var/lib/crossdesk/certs.new /var/lib/crossdesk/certs
sudo chown -R crossdesk:crossdesk /var/lib/crossdesk/certs
sudo systemctl start crossdesk-server
```

To use your own domain certificate, place the chain and key at `api.crossdesk.cn_bundle.crt` and `api.crossdesk.cn.key`, readable by the `crossdesk` user. The running service checks for certificate file changes every 30 seconds and reloads them automatically. With TLS off, certificates are managed by your reverse proxy (for example `certbot renew`) and none of this applies.

### Changing configuration

Edit `/etc/crossdesk/crossdesk.env`, then run `sudo systemctl restart crossdesk-server`. With `CROSSDESK_TLS=1`, changing `EXTERNAL_IP` does **not** regenerate existing certificates; rotate them as above.

### Uninstall

```bash
sudo systemctl disable --now crossdesk-server
sudo rm /etc/systemd/system/crossdesk-server.service /usr/local/bin/crossdesk_server
sudo systemctl daemon-reload
# After confirming you have a backup:
# sudo rm -rf /var/lib/crossdesk /var/log/crossdesk /etc/crossdesk
# sudo userdel crossdesk
```

See [Operations and troubleshooting](OPERATIONS_EN.md) for log retention, offline-device cleanup, capacity tuning, and more.

<a id="migrate"></a>

## 10. Migrate from Docker Compose

The binary and the Docker image share the same directory layout and variables, so existing data can be reused:

1. In the Compose directory, run `sudo docker compose down` and back up `.env` and the data directory.
2. Install the binary (step 1) and create the `crossdesk` user (step 2).
3. Copy the old `.env` to `/etc/crossdesk/crossdesk.env`; add `CROSSDESK_TLS=1` if you want to keep serving WSS / HTTPS directly (otherwise set up a [reverse proxy](#reverse-proxy)). Its `CROSSDESK_DATA_DIR` / `CROSSDESK_LOG_DIR` were already host paths and are used directly by the binary; Compose-only values such as `CROSSDESK_IMAGE` and `COTURN_IMAGE` are ignored.
4. Fix ownership: `sudo chown -R crossdesk:crossdesk /var/lib/crossdesk /var/log/crossdesk` (adjust for custom directories).
5. Configure systemd and Coturn (steps 4 and 5). With `CROSSDESK_TLS=1`, existing certificates stay valid and clients do not need to re-import the root.

<a id="faq"></a>

## FAQ

**`EXTERNAL_IP must be set to generate the TLS certificate`**
Only with `CROSSDESK_TLS=1`. `EXTERNAL_IP` is empty or the configuration file was not loaded. Check the `--config` path and that the `crossdesk` user can read it.

**`cannot read config file`**
The file is missing or unreadable. Apply the `chown root:crossdesk` and `chmod 640` from step 2.

**`cannot create directory ...: Permission denied`**
The data or log directory is not owned by the service user. Run `sudo chown -R crossdesk:crossdesk /var/lib/crossdesk /var/log/crossdesk`; under systemd, also check that `ReadWritePaths` includes them.

**`version 'GLIBC_2.xx' not found`**
The system glibc is too old. Upgrade to Ubuntu 22.04 / Debian 12 or newer, or [build from source](DEPLOYMENT_EN.md#build).

**`Address already in use` at startup**
Find the owner with `sudo ss -lntp | grep 9099`, or change `CROSSDESK_SERVER_PORT` (and update clients and the firewall).

**Log shows `Configured connection capacity reduced by process nofile limit`**
The descriptor limit is too low. Check `LimitNOFILE` under systemd; in the foreground run `ulimit -n 32768` first.

**Clients cannot connect to the server**
Check in order: with a reverse proxy, `443/TCP` is open, the proxy forwards WebSocket upgrades (`Upgrade` / `Connection` headers) to the signaling port, and clients use the proxy's domain; with `CROSSDESK_TLS=1`, `9099/TCP` is open, the client uses the same address as `EXTERNAL_IP` in the certificate, and the root certificate is in the **system** trust store; both clients enabled and saved the self-hosted configuration.

**Clients disconnect after a while, or every client shares one rate limit**
The proxy's `proxy_read_timeout` is too short for idle WebSocket connections (use `3600s` or more), or the proxy's address is missing from `CROSSDESK_TRUSTED_PROXIES` (needed when it is not on loopback), so every client appears as the proxy's IP.

**Clients connect, but remote sessions fail to establish or drop quickly**
Usually TURN is unavailable: confirm Coturn is running, `static-auth-secret` equals `COTURN_AUTH_SECRET`, `3478` and `50000–60000/UDP` are open, and `external-ip` is correct.

**Forgot the admin password**
Read or change `ADMIN_PASSWORD` in the configuration file, then restart the service.
