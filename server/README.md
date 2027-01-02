# Mission Vishwakarma - Telemetry Server (Improvement Data)

Security hardened Django server receiving anonymous usage statistics and system metrics
from Vishwakarma.exe (`code-core/ImprovementData.cpp`). Deployed on a Raspberry Pi behind
a Cloudflare tunnel as **https://mv-server.ramshanker.in**.

## Endpoints

| URL           | Method | Purpose |
|---------------|--------|---------|
| `/api/logs`   | POST   | Telemetry ingestion. Ed448 signature chain required (see below). |
| `/api/login`  | POST   | Reserved for future AccountManager based login. CORS allowed **only** from `https://mv.ramshanker.in` (future website telemetry). Returns 501 for now. |
| `/api/stats`  | GET    | Public dashboard of global, aggregated usage statistics (cached 10 minutes). |
| `/api/health` | GET    | Plain `ok` for tunnel / uptime monitoring. |
| `/api/newsletter/subscribe` | POST | Self-hosted newsletter signup (`NewsLetterSubscriptions` table). |
| `/api/newsletter/unsubscribe/<token>` | GET/POST | One-click newsletter unsubscribe (deletes the row). |

## Authentication of /api/logs

No accounts, no cookies, no PII. Each installation authenticates cryptographically
(mirrors `code-core/AccountManager.cpp`):

1. The installer creates a per-installation Ed448 key pair; the public key is the
   installation's only identity.
2. On every application launch, an ephemeral session key pair is created; its public key
   is signed by the installation key (`sessionKeySignature` in the body).
3. Every request body is signed by the session key; the signature travels in the
   `X-MV-Signature` header.

The server verifies the whole chain before touching the database. Additional protection:
1 MB body cap, per-installation rate limit, idempotent ingestion (retried rows are not
duplicated), strict security headers (CSP, HSTS, nosniff), no Django admin/auth/session
apps installed at all.

## Local development (matches the Debug build of Vishwakarma.exe)

```bash
cd server
python -m venv venv
venv/bin/pip install -r requirements.txt        # Windows: venv\Scripts\pip
python api/pci_ids_embedder.py                  # generates the untracked GPU name table
MV_DEBUG=1 venv/bin/python manage.py migrate
MV_DEBUG=1 venv/bin/python manage.py runserver 127.0.0.1:8000
```

Debug builds of Vishwakarma.exe post to `http://127.0.0.1:8000/api/logs`; release builds
post to `https://mv-server.ramshanker.in/api/logs` (constant `kTelemetryUrl` in
`code-core/ImprovementData.cpp`).

## Raspberry Pi deployment

The origin is never exposed publicly: gunicorn binds to loopback only and the
Cloudflare tunnel makes outbound-only connections to it. Committed deploy assets
live in `deploy/` and `gunicorn.conf.py`. Run as a dedicated unprivileged system
user with the git checkout at `/home/ram/Desktop/Vishwakarma` (read-only to the
service under `ProtectHome=read-only`) and the database on a writable state
directory under `/var/lib`.

```bash
sudo apt update && sudo apt install -y python3-venv git acl

# Dedicated service account (system user, home on the writable state dir).
sudo useradd --system --create-home --home-dir /var/lib/mv-telemetry \
    --shell /usr/sbin/nologin mvtelemetry

# Code (owned by the desktop user; stays read-only to the service under ProtectHome=read-only).
git clone https://github.com/ramshankerji/Vishwakarma.git /home/ram/Desktop/Vishwakarma
cd /home/ram/Desktop/Vishwakarma/server
python3 -m venv venv
./venv/bin/pip install -r requirements.txt

# GPU name table: generated here rather than tracked in git, so it must be written
# outside the service - the service itself never can (ProtectHome=read-only).
# Re-run it after a git pull to pick up newly released GPUs.
python3 api/pci_ids_embedder.py

# Grant mvtelemetry traverse-only access through /home/ram and /home/ram/Desktop
# (keeping /home/ram at 0700) and read/execute access (plus default ACL for future
# git pulls) on the repository.
setfacl -m u:mvtelemetry:--x /home/ram /home/ram/Desktop
setfacl -R -m u:mvtelemetry:rX /home/ram/Desktop/Vishwakarma
setfacl -R -d -m u:mvtelemetry:rX /home/ram/Desktop/Vishwakarma

# Root-only env file with the secret and the DB path.
sudo install -m 600 -o root -g root deploy/mv-telemetry.env.example /etc/mv-telemetry.env
sudo sed -i "s|__SECRET__|$(python3 -c 'import secrets; print(secrets.token_urlsafe(64))')|" \
    /etc/mv-telemetry.env

# Initialise the database in the writable state directory.
sudo -u mvtelemetry MV_SECRET_KEY=dummy MV_DB_PATH=/var/lib/mv-telemetry/db.sqlite3 \
    ./venv/bin/python manage.py migrate

# Install and start the sandboxed service.
sudo cp deploy/mv-telemetry.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable --now mv-telemetry
systemctl status mv-telemetry
```

The systemd unit (`deploy/mv-telemetry.service`) runs gunicorn via
`gunicorn.conf.py` (loopback bind, request-size limits, worker recycling) under a
strict sandbox: read-only filesystem except `/var/lib/mv-telemetry`, no new
privileges, no capabilities, and a `@system-service` syscall filter. Audit it with
`systemd-analyze security mv-telemetry`. In production mode `SECURE_SSL_REDIRECT`
is on, so a plain-HTTP loopback request is 301-redirected to https; smoke-test by
simulating the tunnel's forwarded-proto header:
`curl -sS -H 'X-Forwarded-Proto: https' http://127.0.0.1:8000/api/health` (expects
`ok`). The definitive check is `curl https://mv-server.ramshanker.in/api/health`
once the tunnel is up.

## Upgrading an existing deployment

Pulling new code onto the Pi. Every command runs from `/home/ram/Desktop/Vishwakarma/server`.

```bash
git -C /home/ram/Desktop/Vishwakarma pull --ff-only
cd /home/ram/Desktop/Vishwakarma/server

# Only when requirements.txt changed.
./venv/bin/pip install -r requirements.txt

# Regenerate the untracked GPU name table (stdlib only, so system python3 is enough).
python3 api/pci_ids_embedder.py

# Apply migrations. MV_DB_PATH is not optional here: without it Django falls back to
# BASE_DIR/db.sqlite3 and would migrate a stray empty file instead of the real database.
sudo -u mvtelemetry MV_SECRET_KEY=dummy MV_DB_PATH=/var/lib/mv-telemetry/db.sqlite3 \
    ./venv/bin/python manage.py migrate

# Workers keep serving the old code until they are recycled.
sudo systemctl restart mv-telemetry
journalctl -u mv-telemetry -n 30 --no-pager
```

Never set `MV_DEBUG=1` on the Pi: besides debug mode it disables `SECURE_SSL_REDIRECT`
and HSTS. `MV_SECRET_KEY=dummy` is the right lever for a one-off management command,
since SQLite never uses the key and the settings guard only requires it to be non-empty.

Two bash details that bite when copying these lines apart from each other: `MV_DEBUG=1`
on a line by itself sets a shell variable that is never exported, so the `python` child
process does not see it (`export` it, or use the inline `VAR=value command` prefix as
above); and bash allows no spaces around `=` in an assignment.

`/api/stats` is wrapped in `@cache_page(600)`, so a stale copy of the dashboard can
survive up to ten minutes after the restart before new panels appear.

## Cloudflare tunnel

TLS terminates at Cloudflare; the tunnel forwards plain HTTP to gunicorn on
loopback, so no inbound firewall ports are required.

```bash
# Install cloudflared (check arch with: dpkg --print-architecture).
# 64-bit Pi OS (arm64); use cloudflared-linux-arm.deb for 32-bit (armhf):
curl -L https://github.com/cloudflare/cloudflared/releases/latest/download/cloudflared-linux-arm64.deb -o /tmp/cloudflared.deb
sudo dpkg -i /tmp/cloudflared.deb
cloudflared --version

# Authenticate and create the tunnel:
cloudflared tunnel login
cloudflared tunnel create mv-server
cloudflared tunnel route dns mv-server mv-server.ramshanker.in

# Fill in the tunnel id + credentials path, then run cloudflared as a service:
sudo mkdir -p /etc/cloudflared
sudo cp /home/ram/Desktop/Vishwakarma/server/deploy/cloudflared-config.yml.example /etc/cloudflared/config.yml
sudo nano /etc/cloudflared/config.yml
# Paste the JSON file path shown earlier by cloudflare in above file. To save Ctrl+X
sudo cloudflared service install
sudo systemctl enable --now cloudflared
```

Recommended edge settings: SSL/TLS mode "Full", "Always Use HTTPS" on, and a WAF
rate-limit rule on `/api/logs`. Keep the host firewall default-deny inbound
(`sudo ufw default deny incoming && sudo ufw allow OpenSSH && sudo ufw enable`) —
the tunnel needs no open ports.

## Regenerating the command name mapping

`api/commands.py` maps ribbon command IDs to names for the dashboard and is generated
from `code-core/ListOfCommands.h`. Regenerate after adding commands with:

```bash
python code-miscellaneous/command_names_generator.py
```

The script resolves paths relative to the repository, so it can be run from any
directory.
