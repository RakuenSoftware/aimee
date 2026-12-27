# Deployment

Deploy Server for a human's runtime and personal memory; deploy KB separately for a shared corpus.
They use the same application image and module implementations with independent identities,
Vaults, databases, and models. [Server and KB](SERVER_AND_KB.md) defines the ownership contract.

![Separate Server and optional KB Compose projects, each with home and Vault, PostgreSQL, embedding and Qdrant vector sidecars, and aims-db memory provisioned at first start](images/architecture/deployment.svg)

The topology is current integration behavior. Published image versions and newer memory adapter
builds have distinct support; see [release status](WHATS_NEW.md) before selecting a tag.

## Standard local Server

`compose.yaml` starts a KB-free Server, standardized PostgreSQL, and a local embedder.
`compose.server-managed.yaml` adds Docker-socket access so the browser can manage model containers.
Both use the same application image and PostgreSQL module. Follow the [Quickstart](QUICKSTART.md)
for first-boot credentials. Ordinary storage needs no LUKS host preparation.

```bash
scripts/compose-local.sh -f compose.yaml up -d
# Or, for browser-managed embedding and synthesis:
scripts/compose-local.sh -f compose.server-managed.yaml up -d
```

The application image `ghcr.io/rakuensoftware/aimee` contains both Server and KB compositions.
The Go role module persists an instance UUID and role in the application home before startup.
Later attempts to change role fail. The event-bus host also refuses a second or conflicting role.
This is one application image; PostgreSQL and model services remain separate containers.

The standard PostgreSQL image is `ghcr.io/rakuensoftware/aimee-postgres`, with PostgreSQL 18,
pgvector, pgvectorscale, and optional LUKS2 storage. Both roles use it. Server personal
memory uses local tables and vectors; the optional KB holds shared knowledge behind its own API.

## Optional shared KB

Install a KB separately using `compose.kb.yaml` and a distinct Compose project. It has its own
Vault, PostgreSQL store, embedder, and optional synthesis. Never reuse a Server home or
PostgreSQL volume for a KB. The base Server compose and web wizard do not install this deployment.

A KB requires database role passwords and an authority bearer. Server-to-KB access also requires an
enrolled client identity and a matching service-identity credential. For a connection authorized as
`service:aimee-server`, both independent token values use the prefix `scope:service:aimee-server:`.
Generate separate unpredictable secrets for them. Set `AIMEE_KB_HOST` to the DNS name that clients
will actually reach before first boot; that name is included in the service certificate.

```bash
# Use a separate private environment file containing the KB's three SQL passwords
# and AIMEE_KB_API_BEARER_TOKEN. The service identity is first-boot Vault input.
export AIMEE_KB_SERVICE_IDENTITY_TOKEN="scope:service:aimee-server:$(openssl rand -hex 32)"
scripts/aimee-compose-vault-bootstrap.sh -p team-kb -e kb.env -f compose.kb.yaml kb
unset AIMEE_KB_SERVICE_IDENTITY_TOKEN
scripts/compose-local.sh --env-file kb.env -p team-kb -f compose.kb.yaml up -d
scripts/compose-local.sh --env-file kb.env -p team-kb -f compose.kb.yaml exec -u aimee aimee-kb   aimee-kb enroll --host=kb.example.internal --port=8745 --scope=service:aimee-server
```

The last command returns a sensitive, single-use `aimee://` enrollment string. Enter it in the
Server's **Settings → Knowledge base** together with the two matching service credentials, then
restart Server when Settings requests it. The connection is optional: an unreachable KB does not
move personal data to shared storage or prevent local personal-memory operations.

The same volume suffixes appear in both Compose files for compatibility. The distinct Compose
project is what separates their actual volumes. A shared image, volume suffix, or PostgreSQL
schema implementation does not make it safe to reuse another instance's state.

## Model services

Model services belong to the composition using them. Server creates its own model identities from
its Vault; a KB does the same. Private TLS material is materialized only into private tmpfs volumes.
Embedding and synthesis have separate identities and internal network endpoints.

Local embedding starts by default. Synthesis is optional through the `synthesis` Compose profile or
managed model setup. Both roles can use external model endpoints instead. Remote embedding sends
input text to the configured provider; local embedding keeps it on the deployment host. The native
and Go clients validate the managed model services through fixed mutual-TLS profiles.

## PostgreSQL storage and volumes

Each composition owns these durable volumes:

| Volume suffix | Contents |
| --- | --- |
| `aimee-server-home` | Instance identity, local Vault, configuration, audit and application artifacts; the shared name also applies to KB |
| `aimee-postgres-encrypted` | Ordinary database directory by default; LUKS2 container and manifest when explicitly enabled. Historical volume name retained for safe upgrades |
| `aimee-server-workspaces` | Workspace files |
| `aimee-store-tls` | PostgreSQL public certificate for clients |
| `aimee-postgres-control` (LUKS only) | Local unlock control socket; no persistent key |

The default `plain` storage mode keeps PostgreSQL data and its private TLS key under
`/var/lib/aimee-postgres/plain` on the ordinary volume. It does not provide database encryption
at rest. SQL TLS, scoped database roles, and application Vault credentials remain enabled.
The three model TLS volumes remain private tmpfs volumes.

### Optional LUKS encryption

Add the matching overlay to explicitly enable LUKS: `compose.luks.yaml` for Server or
`compose.kb.luks.yaml` for KB. The overlay sets `AIMEE_POSTGRES_STORAGE=luks`, attaches the
Vault unlock socket, and grants PostgreSQL the required device access. Direct image users may
set that variable themselves, but must also arrange the devices, capabilities, and owning
application's unlock connection. An unknown storage mode is rejected.

The operator is responsible for LUKS support on the **Docker daemon's Linux host**, including
loop and dm-crypt/device-mapper support, control devices, `SYS_ADMIN`, and memory locking.
Docker Desktop users who opt in must provide those features inside its Linux backend;
they are not prerequisites for the default deployment. The launcher does not inspect a
Windows client or mistake it for a remote Docker daemon's host.

For a local Linux Docker host:

```bash
sudo modprobe loop
sudo modprobe dm_mod
sudo modprobe dm_crypt
export AIMEE_DEVICE_MAPPER_MAJOR=$(awk '$2 == "device-mapper" {print $1}' /proc/devices)
scripts/compose-local.sh -f compose.yaml -f compose.luks.yaml up -d
# Separate KB project:
# scripts/compose-local.sh --env-file kb.env -p team-kb -f compose.kb.yaml -f compose.kb.luks.yaml up -d
```

Keep the same overlays for subsequent Compose commands. For browser-managed Server models,
use `-f compose.server-managed.yaml -f compose.luks.yaml`.

In LUKS mode, PostgreSQL data, private TLS keys, and database logs stay inside the encrypted
filesystem. Its 32-byte passphrase persists only in the owning Vault; private pipes and
protected memory carry it during unlock. There is no plaintext fallback if unlock or host
support fails. `AIMEE_POSTGRES_VOLUME_MIB` defaults to 32768 MiB and applies only to LUKS;
changing the size of an existing encrypted store is refused.

Both modes use the same persistent volume identity. Plain mode refuses an existing LUKS
store; LUKS refuses an existing plain store. Enabling or disabling an overlay does not convert
existing data. Use an explicit backup/restore into a separate store when changing modes.
Existing encrypted deployments must retain the LUKS overlay when upgrading.

SQL role passwords are separate PostgreSQL bootstrap credentials. The PostgreSQL container
receives them for role initialization. Before creating the application, `scripts/compose-local.sh`
streams its fixed SQL credentials and optional KB authority into Vault through a disposable
container. Long-lived application metadata contains no SQL or enrollment credentials. The
PostgreSQL Go module retrieves only its runtime and migration DSNs through an attested local
Vault resource. These credentials are distinct from the LUKS passphrase.

### Container log caps and runtime memory limits

`compose.yaml` and `compose.kb.yaml` cap `json-file` container logs at **50m** with **3**
rotated files on every service (`x-logging`) and set `MALLOC_ARENA_MAX=2` on the application
service to bound glibc arena RSS growth. `aimee-memory-init` accepts `AIMEE_MEMORY_TYPED_FACTS`
(default `on`), `SYNTHESIS_MODEL`, and `SYNTHESIS_ENDPOINT`, so switching synthesis models works
on a plain `docker compose up -d` restart without retracting historical extracted facts.

## Embedded Linux runtime

Use the embedded deployment profile for native local Linux installs (such as SmoothLLM) without
running containers. `make -C src embedded` builds a single combined native Linux binary
(`aimee-embedded`) that embeds **both `aimee-server` and the full thin client (`aimee`)** into
one multicall executable:

- **`aimee`** (symlink to `aimee-embedded`) or **`aimee-embedded cli ...`** runs the full thin
  client directly over the co-located Unix domain socket (`unix:/var/lib/aimee/aimee-http.sock`)
  with kernel `SO_PEERCRED` attestation, so no HTTPS, TLS cert pinning, mTLS client certs, or
  bearer tokens are required on the same host.
- **`aimee-server`** (symlink to `aimee-embedded`) or **`aimee-embedded server ...`** runs the
  embedded server daemon.
- **`aimee-native`** connects directly over the same local Unix domain socket
  (`aimee-native connect-embedded --socket /var/lib/aimee/aimee-http.sock` or
  `aimee-native connect-aimee --aimee-home /var/lib/aimee`), avoiding HTTPS/mTLS on the same box
  while still supporting remote mTLS when hooked up to a remote full Aimee authority.

`install-embedded.sh` installs the embedded runtime as a native Linux systemd service
(`aimee-embedded.service`) and omits full-container tools (`code-server`, `aimee-wfe`,
`aimee-delegate-egress`, `aimee-forwarder`, `aimee-kb*`, `ast-grep`, `gh`, workflows, and
roundtables).

```bash
# Build native Linux embedded runtime + install directly on the host (no container required):
make -C src embedded
sudo ./install-embedded.sh install --from-source .

# Or assemble and install from a standalone native Linux tarball:
./scripts/package-embedded-tarball.sh --out dist/aimee-embedded-linux-amd64.tar.gz --from-source .
sudo ./install-embedded.sh install --from-tarball dist/aimee-embedded-linux-amd64.tar.gz

# Inspect service state, multicall binary, local UDS, models.json, and aimee-native:
./install-embedded.sh status --json
```

Subcommands:

- **`install`** installs the combined `aimee-embedded` binary (with `aimee` and `aimee-server`
  multicall symlinks), the full thin-client C SDK (`libaimee-client.so`,
  `include/aimee-client/cli_client.h`, `lib/pkgconfig/aimee-client.pc`), the `aimee-proxy.service`
  systemd user unit, `/etc/default/aimee-embedded`, and `aimee-embedded.service`. It sets
  `$AIMEE_HOME` to `0710` (`aimee:aimee`) and `aimee-http.sock` to `0660`, grants `--operator-user`
  and `aimee-native` group access to local UDS, auto-provisions local PostgreSQL when available,
  auto-discovers local OpenAI-compatible inference endpoints (`:8000` SmoothInfer/Radiance/vLLM,
  `:8080` llama.cpp, `:30000` SGLang, `:11434` Ollama) into `$AIMEE_HOME/models.json`, and
  automatically wires `aimee-native` over direct local UDS (zero HTTPS on the same box).
- **`configure`** runs the idempotent auto-configuration helper (`aimee-embedded-configure`)
  on demand: seeds `aimee.yaml`, syncs discovered local LLM models into `$AIMEE_HOME/models.json`,
  probes optional local Qdrant/embedder endpoints (auto-enabling `AIMEE_MEMORY_TYPED_FACTS=on`
  when both embedder and synthesis endpoint are present), grants `--operator-user` local UDS group
  access, and connects/configures `aimee-native` directly over local UDS (falling back to local
  mTLS only for older pre-UDS `aimee-native` binaries).
- **`hookup`** optionally pairs the host with a remote full-fat Aimee authority over HTTPS/mTLS
  (`--mode remote --upstream-url https://... --invitation-stdin`), automatically switching
  `aimee-native` (`connect-aimee`) to that remote profile while keeping secrets out of argv and
  environment files.
- **`status`** checks installed `aimee-embedded` multicall binary/symlinks, full thin client
  SDK/proxy unit, systemd state, embedded settings, local LLM `models.json`, `aimee-native`
  UDS/mTLS connection state, and profile file permissions. Add `--json` for machine-readable output.
- **`uninstall`** stops and disables the systemd services and removes installed embedded and
  thin-client files. Add `--purge` to delete data and configuration directories.

Installation sources:

- **`--from-source <dir>`** (default) installs native Linux binaries directly from a compiled Aimee
  source tree (`make -C src embedded`).
- **`--from-tarball <path|url>`** installs a prebuilt native Linux tarball produced by
  `scripts/package-embedded-tarball.sh`. Pair with `--sha256 <hex>` to verify the archive.
- **`--stage-dir <dir>`** writes the installed layout into a staging rootfs without mutating the
  running host.

Embedded `aimee-runtime-web` settings (written to `/etc/default/aimee-embedded` by the installer):

- **`AIMEE_DEPLOYMENT_PROFILE=embedded`** removes appliance-administration UI chrome and restricts
  routes to the embedded surface.
- **`AIMEE_WEB_BASE_PATH`** mounts the SPA and its redirects under a subpath (default `/aimee-app`).
- **`AIMEE_WEB_BIND`** sets the listener address (default `127.0.0.1:8444`).
- **`AIMEE_WEB_NO_TLS=1`** disables TLS behind a local reverse proxy. `aimee-runtime-web` refuses
  `AIMEE_WEB_NO_TLS=1` on any non-loopback bind address.
- **`AIMEE_UPSTREAM_URL`** records the full Aimee server this embedded instance pairs with.
- **`AIMEE_WEB_TRUSTED_PROXY_SECRET_FILE`** points to a root- or group-readable (`0600`/`0640`,
  never world-readable or symlinked) shared secret file (>= 32 bytes) for loopback reverse-proxy
  user forwarding. When set, `aimee-runtime-web` fails closed unless requests arrive over loopback
  with a matching `X-Aimee-Proxy-Secret` header and a valid forwarded username in
  **`AIMEE_WEB_TRUSTED_PROXY_USER_HEADER`** (default `X-Aimee-Forwarded-User`), disables local
  password login, records **`AIMEE_WEB_TRUSTED_PROXY_ADMIN_USER`** (default `admin`) as the initial
  administrator, and activates each forwarded user's `aims-db` personal memory scope automatically.
- **`AIMEE_MEMORY_PROVISION=on`** (default) provisions `aims-db` and Aimee native memory on boot
  from `/opt/aimee/memory` into `/opt/aims-memory` so embedded hosts run the full LLM, memory,
  and `aimee-native` stack (including optional `AIMEE_QDRANT_URL`, `EMBEDDER_URL`,
  `SYNTHESIS_ENDPOINT`, and `SYNTHESIS_MODEL`).

Pass `--smoothllm` with `--non-interactive --json` to apply the SmoothLLM host defaults
(`/aimee-app`, `127.0.0.1:8444`, plaintext loopback behind nginx, zero-secret enrollment).

Limits:

- Embedded installation supports Linux hosts only.
- Workflows, roundtables, `code-server`, and KB hosting require the full Compose deployment.

## Volumes and backup

Back up the application home and PostgreSQL volume as a matched instance. In LUKS mode, losing the
Vault loses the LUKS key. Losing the application's own Vault root key also makes that Vault
unreadable. Never regenerate either as a recovery shortcut.

The default software-custody Vault stores its root key beside its encrypted entries. A complete
backup therefore includes both key and ciphertext. Encrypt matched backups independently and
keep that backup recovery key separate; an unencrypted matched copy is recoverable, not
self-protecting against backup theft. Vault does not encrypt the separate aims-db memory home,
canonical source history, or all application logs; host intake seals recognized PII into Vault
and leaves principal-scoped `[[vault:v1:...]]` references in those stores.

Take PostgreSQL-native consistent dumps while the store is open, or stop writes and shut down the
composition before taking matched volume snapshots. Protect plaintext dump exports separately.
Include workspace files, audit ledgers, seals, and off-host witness state. Test restoring into an
isolated project with the same role and original Vault. An encrypted database backup alone is
insufficient to restore service.

`docker compose down` retains volumes; `down --volumes` deletes them. Legacy plaintext PostgreSQL
migration is explicit and preserves the old source for rollback; see [Upgrading](UPGRADING.md).

## Network ports

| Service | Default host port | Exposure |
| --- | ---: | --- |
| Browser | 8443 | HTTPS |
| Server API | 8743 | Enrolled clients |
| Optional KB | 8745 | Mutual TLS |
| KB health | 8741 | Host loopback only |
| PostgreSQL and local models | None | Private Compose networks |

Keep the KB reachable only by intended clients and preserve all three authentication layers:
client certificate, authority bearer, and service identity. Use the standard composition without
Docker-socket access when models are managed outside the browser.

### Git forge credential

`aimee git pr` and the other forge API calls authenticate with one environment-wide
token, held in the **server principal's** Vault as `(git, forge_token)`. It is the
only slot those calls read, and nothing outside the server ever sees it: agents and
sessions can use `aimee git`, but cannot read the token back out.

Supply it at first boot as `AIMEE_FORGE_TOKEN`, which the server seals and then
unsets. If a deployment came up without it, seal it afterwards instead of
re-creating the stack. Run it as the Vault owner, the same way the webchat seal
does, so the entry is not written by root:

```bash
# inside the server container
printf '%s' "$TOKEN" | runuser -u aimee -- aimee-server --forge-vault-seal forge_token
```

No restart is needed: the next forge call reads the new value straight from
Vault.

The secret travels on stdin only, never argv or an environment mapping, so it
cannot leak through a process list or `/proc`. Re-sealing replaces the value, so
this is also how you rotate. Note that `aimee vault set git forge_token ...` is
**not** a substitute: it stores under the calling principal, which the forge
reader never consults.

Symptom of a missing token: every `aimee git pr` action fails with
`no github credential`, while `aimee git push` keeps working because it
authenticates over SSH.

## Upgrade

See [Upgrading](UPGRADING.md). Role changes and PostgreSQL storage migration are distinct from
replacing an application image. Keep the old deployment and its backups until the new one has
passed a restore and application-data check.

## PostgreSQL provisioning

The store image requires `POSTGRES_USER=postgres`. Fresh databases provision separate
`aimee_store_migrator` and `aimee_store_runtime` roles. On restart, the image refreshes
those credentials before opening TCP and preserves application object ownership and
restricted grants. Domain schema changes run through the migration owner.

Automatic adoption of older database layouts is removed. Startup does not rename
`aimee_shared`, discover an `aimee` administrator, or transfer existing application
objects. Existing volumes must already use the current database and role layout.

## Memory

The application image carries the memory implementation as a vendored binary bundle and provisions
it per deployment. `compose.yaml` and `compose.kb.yaml` define a one-shot `aimee-memory-init`
service that runs `aimee-memory-provision` before the application starts:

| Situation | What provisioning does |
| --- | --- |
| First start | Generates the instance's memory identity, grants and owner key; prepares the installation in the `aimee-memory` volume; creates `private-memory/<role>` in the home volume. |
| Later starts | Verifies the installation and changes nothing. |
| After an image update, or a change in the served accounts, shared scopes or embedder | Prepares the installation again under the same identity; the owner key and stored memory are kept. An image update is refused while the application is running: stop the stack, then start it again. A changed account list, shared scope or embedder found while the application runs, such as a browser login created since the last start, keeps the current installation and takes effect at the next start. |

Start and restart the stack through `scripts/compose-local.sh` (or `scripts/compose-vault-init.py`
followed by `docker compose up`). The helper reads the embedder image's identity, which memory pins
for vector retrieval, and runs provisioning before it seals credentials. A plain
`docker compose up` still verifies an existing installation but cannot supply that identity.

Storage and recovery:

- The application mounts the `aimee-memory` volume read-only. It holds prepared executables,
  grants and configuration only and can be regenerated; it needs no backup.
- Memory records, configuration and the owner key live under `private-memory/` in the home volume
  (`aimee-server-home`). Back that volume up and restore it together with the Vault and the
  PostgreSQL store. Without `private-memory/inputs-<role>` an installation cannot be re-prepared.
- A Server serves personal memory for the runtime account `aimee`, every browser login, and any
  further account named in `AIMEE_MEMORY_ACCOUNTS` (comma-separated), at most 32 in all. The
  list is re-evaluated at each start; a browser login created while the stack runs gets personal
  memory after the next restart, and until then its memory commands are refused.
- A KB serves the shared scopes in `AIMEE_MEMORY_SHARED_SCOPES`, comma-separated: `global`,
  `project:NAME`, `workspace:NAME`, and `project:*` / `workspace:*` for every project or
  workspace. The default, `global,project:*,workspace:*`, serves any scope a caller names, as
  1.0.x did. `global` is always included. With an exact list, a project or workspace that is not
  listed cannot be written; a store into one is refused with a message naming this setting, and
  reads there return only global memory. Add it and restart the KB.
  Shared facts are stored as written, with no extraction pipeline.
- `AIMEE_MEMORY_PROVISION=off` skips provisioning and creates only the mount points. An instance
  with no installation then runs without memory (`missing_module: memory`, not ready); an existing
  installation is left untouched and stays active.

Requirements and limits:

- Docker Engine 26 or later and Compose 2.26 or later, for volume subpath mounts.
- Server images are published for `linux/amd64` only; the memory bundle exists for that platform,
  and the image build refuses any other.
- An instance without a provisioned installation is not ready (`/v1/ready` returns `503`) and
  answers memory commands with `503`.
- A composition without a local `aimee-embedder` service is provisioned without vector retrieval.

See [Memory boundary](MEMORY.md) and the [memory module](modules/memory.md).

