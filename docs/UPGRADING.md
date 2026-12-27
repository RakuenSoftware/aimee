# Upgrading

## Upgrade from 1.2.x

Existing 1.2.0, 1.2.1, and 1.2.2 Server and KB deployments upgrade to 1.3.0 in place on their
existing volumes. No data wipe runs, and stored memory, Vault custody, PostgreSQL state, and
Qdrant vectors stay intact.

### What changes

- **Compose defaults harden storage and memory.** `compose.yaml` and `compose.kb.yaml` add
  json-file log rotation (`50m` x `3` files) to every service, set `MALLOC_ARENA_MAX=2` on the
  application service to cap glibc arena RSS growth, and pass `AIMEE_MEMORY_TYPED_FACTS`,
  `SYNTHESIS_MODEL`, and `SYNTHESIS_ENDPOINT` to `aimee-memory-init`.
- **Plain restarts handle synthesis model swaps.** With the updated Compose files, changing
  `SYNTHESIS_MODEL` or `SYNTHESIS_ENDPOINT` and running `docker compose up -d` re-provisions the
  processing worker without manual steps or cascade retraction of historical extracted facts.
- **Raw turn dumping is off by default.** Whole-session chatlog synthesis replaces raw
  per-turn episode dumping as the default path.
- **Embedder and synthesis locks stay compatible.** Synthesis (`b10219`) and embedder images are
  unchanged from 1.2.2, so existing vector spaces continue without re-embedding.

### Procedure

Run this once per instance (Server and KB separately, each in its own Compose project):

1. **Back up** the application home, Vault, PostgreSQL, workspaces, and audit evidence as a
   matched set, and record the running 1.2.x image digests.
2. **Update the Compose files** (`compose.yaml` or `compose.kb.yaml`) from the 1.3.0 checkout so
   log caps, `MALLOC_ARENA_MAX`, and `aimee-memory-init` synthesis variables apply. Keep your
   existing environment file and LUKS overlay if used.
3. **Pull and restart** on the same project and volumes:

   ```sh
   docker compose -p <project> -f compose.yaml pull
   docker compose -p <project> -f compose.yaml up -d
   ```

4. **Verify readiness.** Confirm `GET /v1/ready` returns `"ready": true` on Server (or
   `GET /v1/health` reports `memory_ready: true` on KB).
5. **Refresh client plugins if you use OpenCode.** Update your local `aimee` thin client from the
   `v1.3.0` release and run `AIMEE_CONFIGURE_CLIENT_INTEGRATIONS_ONLY=1 aimee` so
   `~/.config/opencode/plugins/aimee-worktrees.js` picks up the async v2 plugin (`Bun.spawn`) and
   mid-turn yield hooks. Restart open OpenCode sessions to reload the plugin.

If you are upgrading from 1.1.x, follow the clean-install path in the
[1.2.0 release notes](releases/v1.2.0/RELEASE_NOTES.md) instead.

## Upgrade from 1.0.2

This section covers an existing 1.0.x Server or KB moving to 1.1.0. The
procedure and every outcome below were run against a 1.0.2 Server and a 1.0.2 KB that held
memories, upgraded in place on their existing volumes.

### What changes

- **Memory is a separate implementation that ships in the image.** 1.0.2 served memory from a
  built-in owner. From 1.1.0 the application image carries a memory implementation as a binary
  bundle and provisions it for each deployment ([Memory boundary](MEMORY.md),
  [Deployment](DEPLOYMENT.md#memory)). The first start of the new images runs the one-shot
  `aimee-memory-init` service, which creates the installation; no separate install step exists.
- **A KB serves global and every project and workspace by default, as 1.0.x did.**
  `AIMEE_MEMORY_SHARED_SCOPES` can restrict it to an exact list. See the KB note under the
  procedure.
- **Existing memories are kept but not served.** The upgrade does not drop or rewrite the
  1.0.x memory tables: a Server's personal memories stay in `user_memories` and a KB's shared
  memories stay in `memories`. The new implementation starts with its own empty store and never
  reads those tables, so memory list, search and recall are empty until the records are imported
  with `scripts/upgrade/migrate-memory.py`.
- **PII belongs in Vault, with an opaque reference in memory.** Raw PII must not be
  stored in ordinary memory, derived facts, embeddings or model context. Refusing a
  memory write is not a completed Vault-backed write. Host intake now seals recognized
  private values before ordinary memory commands, provider requests and canonical capture,
  and leaves stable, principal-scoped `[[vault:v1:…]]` locators in their place. These
  locators are data, not permission to read a secret. The local detector covers the
  tested email, phone, IP, identity, credential, name and postal-address forms; it is a
  bounded recognizer, not a guarantee that arbitrary free text has been classified.
  The optional protected-intake profile keeps its separate Native proof contract.
- **The Compose files change.** `compose.yaml` and `compose.kb.yaml` gain the `aimee-memory-init`
  service, an `aimee-memory` volume, and mounts of `private-memory/<role>` from the home volume
  into the application. Use the files from this release; a deployment kept on its 1.0.2 Compose
  file starts the new image without memory (`missing_module: memory`, not ready). These mounts
  need Docker Engine 26 or later and Compose 2.26 or later.
- **Keep the existing vector-space identity during an in-place upgrade.** Pin the running
  embedder by its immutable image digest before changing application tags. The published
  1.0.2 embedder reports the complete identity needed by this release. A newer embedder image
  can have a different implementation identity even with the same model name and dimensions;
  a KB containing existing vectors correctly refuses that change. Upgrade the application and
  PostgreSQL while retaining the original embedder. Changing vector spaces is a separate
  re-embedding operation, not an automatic part of this upgrade. Fresh deployments use this
  release's default embedder.
- **The image is `linux/amd64` for memory.** The memory bundle exists for that platform only. An
  image for another platform has no memory and its provisioning service fails with a message.
- **Memory commands are declared by the implementation.** The fixed `/v1/memory/*` routes used
  by 1.0.2 clients are unchanged. `/v1/commands/memory.<verb>`, which answered `no such command`
  in 1.0.2, now reaches every memory command the implementation declares on the RPC surface, and
  returns `404` for one it does not declare.
- **Oversized provider requests are classified by the host.** A request that overflows the
  deployment or caller byte budget is refused as `request_budget_exceeded` (HTTP 413).

The project, volumes, role identity, Vault and PostgreSQL layout are reused. The checks in
[Upgrade to the 1.0.0 deployment](#upgrade-to-the-100-deployment) still apply to a database older
than the current layout.

### Procedure

Run it once per instance. A Server and a KB are upgraded separately, each in its own Compose
project. The examples use a Server; the KB differences are listed after them.

1. **Back up.** Stop writers and back up the application home, Vault, PostgreSQL, workspaces and
   audit evidence as a matched set, and record the 1.0.2 image digests. Save the exact embedder
   repository digest in the deployment environment as `AIMEE_EMBEDDER_IMAGE` and retain it
   throughout these steps, including application and PostgreSQL image changes. The new version applies
   schema migrations, so going back means restoring this backup onto the 1.0.2 images.

2. **Export the existing memories.** The export is read-only and can run before or after the
   image change, as long as PostgreSQL is up. It writes a private snapshot (mode 0600) and
   refuses to overwrite one:

   ```sh
   python3 scripts/upgrade/migrate-memory.py export --placement server \
     --psql "docker compose -p <project> -f compose.yaml exec -T aimee-store-db psql -U postgres -d aimee_store" \
     --file /secure/personal-memory.jsonl
   ```

   Only active, unexpired records with no erasure intent are exported. Retired, merged, expired
   and unavailable memories remain retained and are not reactivated. Their payloads are protected during import.

3. **Stop the stack, then start the new images on the same project and volumes** with this
   release's Compose files:

   ```sh
   docker compose -p <project> -f compose.yaml down
   scripts/compose-local.sh -p <project> -f compose.yaml up -d
   ```

   Use the project name, environment file and overrides the deployment already has, including
   the LUKS overlay for an encrypted store. `down` without `-v` keeps every volume. The helper
   prints `[memory-provision]` lines; the last one reads
   `memory installation created for server`.

4. **Wait for readiness.** `GET /v1/ready` must report `"ready": true` with an empty
   `missing_module`. On a KB, read `GET /v1/health`; `memory_ready` must be true. Memory is
   working and empty at this point.

5. **Protect retained data and import.** Keep legacy writers stopped. Run the tool on the
   host with the same PostgreSQL owner connection used for export, forwarding only the
   public memory API into the application as the owning PAM user (`aimee` in this example).
   Copy both transport files; do not copy the private snapshot into the container:

   ```sh
   docker compose -p <project> -f compose.yaml cp scripts/upgrade/migrate-memory.py aimee-server:/tmp/
   docker compose -p <project> -f compose.yaml cp scripts/upgrade/memory_custody.py aimee-server:/tmp/
   python3 scripts/upgrade/migrate-memory.py import --placement server \
     --file /secure/personal-memory.jsonl \
     --psql "docker compose -p <project> -f compose.yaml exec -T aimee-store-db psql -U postgres -d aimee_store" \
     --api-command "docker compose -p <project> -f compose.yaml exec -T -u aimee aimee-server python3 /tmp/migrate-memory.py rpc --placement server" \
     --dry-run
   ```

   Repeat that host command without `--dry-run` to apply it. A dry run checks placement and
   readiness without sealing values or changing SQL. The actual import first screens the
   snapshot and every retained legacy memory payload, including retired rows, personal
   versions, correction proposals and shared rejection records. PII enters the authenticated
   encrypted Vault; SQL and the snapshot retain opaque references. The protection transaction
   preserves primary keys, revision numbers, lifecycle, authority and original proposal
   digests. A proposal digest continues to attest the original payload recovered from Vault.
   The append-only `aimee_legacy_memory_custody` index retains a Vault reference and SHA-256
   for every exact original payload, including its JSON escaping, so original proposal
   digests can still be verified after recovery. User triggers are disabled only under
   exclusive locks inside that transaction and restored
   to their original modes before commit; internal foreign-key triggers stay enabled. A
   changed source or failed update aborts the transaction. Keep a matched encrypted backup.

   The tool rechecks snapshot metadata against the eligible source rows before writing; if
   eligibility or authorship changed, export a fresh snapshot. Only eligible active snapshot
   records enter the new memory implementation, retaining their validity bounds. Each carries
   its old id and revision in an idempotency key, so interrupted imports can be retried.
   A non-zero exit means migration is incomplete; it must not be treated as successful PII
   custody. Use the intended owner's PAM name instead of `aimee` for their personal store.

6. **Verify and retain.** List and search memory, confirm PII is represented by Vault
   references, and verify authenticated recovery of the original value from the backed-up
   Vault. Retain the protected snapshot and original SQL history. Keep the Vault, application
   home and database backups together; opaque references require that exact Vault material.

For a **KB**, use `--placement kb`, the `compose.kb.yaml` project and the `aimee-kb` service. The
export reads `memories`; the import calls the KB's authenticated loopback API and needs its API
bearer token in `AIMEE_KB_API_BEARER_TOKEN` or `--token-file` on the container-side `rpc` command.
Pass the KB owner SQL connection to the host-side import as `--psql`, just as for a Server. A KB serves every project and
workspace by default, so the snapshot's scopes need no preparation. If the KB restricts
`AIMEE_MEMORY_SHARED_SCOPES` to an exact list, include the scopes the snapshot uses before step 3:

```sh
python3 scripts/upgrade/migrate-memory.py scopes --file /secure/shared-memory.jsonl
# prints, for example: global,project:apollo,workspace:/srv/ws
```

A project or workspace outside a restricted list cannot be written or read; the import reports
its records as failed, and running it again after adding the scope and restarting the KB places
them. A record in any scope other than global, project or workspace is reported as not placeable
and left for a manual decision.

### What the import does and does not carry

| Carried | Not carried |
| --- | --- |
| key, content, kind, tier, confidence, validity bounds | record ids (the implementation assigns new ones) |
| scope (personal; global, project, workspace on a KB) | revision history and correction proposals |
| KB `use_cases` | use counts and last-used times |
| authority: user-stated and human-reviewed records are stored with user authority, all others with model authority | embeddings and derived indexes, which the implementation rebuilds |

A 1.0.2 deployment that had selected **Cognee or Hillock** as its memory backend kept its records
in that backend's catalog, not in these PostgreSQL tables. Both adapters are removed in this
release and `migrate-memory.py` does not read their catalogs. Keep the catalog files and their
`erasures.json`; moving those records is a separate, backend-specific conversion that must map
identities and retained erasure authority before the records are served again.

The import uses only the public `memory.store` and `memory.list` commands. If the implementation
refuses a record, the failure is printed
with its kind and message and nothing is lost: the snapshot and the old table still hold it.

### Later image updates

From 1.1.0 onward a memory installation belongs to the image that prepared it. To move to a newer
image, stop the stack and start it again through the helper:

```sh
docker compose -p <project> -f compose.yaml down
scripts/compose-local.sh -p <project> -f compose.yaml up -d
```

Provisioning notices the changed image, prepares the installation again under the same memory
identity and keeps the owner key and stored memory; it prints
`memory installation for server re-prepared; stored memory kept`. It refuses to do this while the
application is still running, with a message saying to stop it first. The same happens when the
accounts it serves, `AIMEE_MEMORY_SHARED_SCOPES` or the embedder image change.

## Upgrade to the 1.0.0 deployment

The 1.0.0 release followed published 0.4.6 and the earlier 0.4.2 topology transition.
It additionally retired the native DB2 provider and removed automatic
legacy database/role reconciliation. A new image is not a database-layout migration.

Back up the application home, Vault, PostgreSQL, workspaces and audit evidence as a matched set.
Record image digests and volume mappings. Restore the backup in a disposable deployment before
changing the running instance. Preserve its immutable Server or KB identity, enrollment and home;
changing `AIMEE_INSTANCE_ROLE` on an existing instance fails.

Server and KB share one application image but have separate homes, Vaults and stores. Standard
`compose.yaml` starts Server, PostgreSQL and embedding. A KB uses a separate `compose.kb.yaml`
project. LUKS remains opt-in: include the matching [overlay](DEPLOYMENT.md#optional-luks-encryption)
in every command for an existing encrypted store. Selecting the other storage mode fails rather
than converting the data.

### Check the database layout before starting the new image

Current fresh provisioning uses database `aimee_store`, administrator `postgres`, and distinct
`aimee_store_migrator` and `aimee_store_runtime` roles. Existing current-layout volumes retain their
ownership and ACLs while credentials refresh. Startup no longer discovers an old `aimee`
administrator, renames `aimee_shared`, transfers existing application objects or repairs old grants.
Both roles use the Go PostgreSQL provider via `AIMEE_STORE_URL` and
`AIMEE_STORE_MIGRATION_URL`; `AIMEE_DB2_URL` is not a fallback.

For an older database layout, stop writers, take a PostgreSQL-native logical dump and restore into
a separately provisioned current-layout test deployment. Verify schema history, object ownership,
RLS, restricted runtime access and retained records before cutover. A database administrator must
reconcile imported ownership and grants explicitly; restoring old grants over fresh provisioning
can undo the runtime/migrator boundary. There is no general automatic conversion recipe in current
startup. Keep the original store and home untouched for rollback.

The storage helper can copy a stopped PostgreSQL 18 filesystem cluster mounted read-only at
`/mnt/aimee-postgres-legacy` into staged plain or encrypted storage. That physical copy does not
convert database names, roles, ownership or ACLs. Use it only after establishing that the cluster
already meets the current layout. Other PostgreSQL major versions require a supported logical or
PostgreSQL-native upgrade procedure. Never mount a live cluster for copying.

### Preserve Vault custody and connection identity

When changing store endpoints, stop the application and migrate only the copied home's SQL
connections using the existing helper:

```sh
python3 scripts/compose-vault-init.py --migrate-store-connections \
  -p upgraded-kb -f compose.kb.yaml -f upgrade.override.yaml up
scripts/compose-local.sh -p upgraded-kb -f compose.kb.yaml -f upgrade.override.yaml up -d
```

Use the same project, environment file and overrides. The first command seals the new runtime and
migration DSNs without starting services. Its one-shot `AIMEE_VAULT_STORE_MIGRATION=1` control
replaces those two connection values; ordinary startup preserves existing credentials. Do not
persist that control or the broader `AIMEE_VAULT_ENV_OVERWRITE` setting.

Verify runtime and migration DSNs resolve to the same database and namespace with distinct roles.
Preserve database passwords, TLS, enrollment and the local Vault. With LUKS, the Vault is the
persistent custodian of the volume key; losing it can make the database unrecoverable.

### Verify before retiring the old deployment

Check application and database readiness, client enrollment, personal store/get/search, private code,
shared KB access when configured, workflow recovery and audit verification. From 1.1.0 memory is
served by the implementation provisioned from the image; see
[Upgrade from 1.0.2](#upgrade-from-102).

Retain the original home, database, snapshots and image until the cutover and restore checks pass.
Encryption of the new volume does not encrypt old backups or discarded storage blocks. Sanitize
retired media under the operator's retention policy.

Instance-level KB credentials previously stored under the reserved `server` principal in the KB
PostgreSQL Vault migrate into the local instance Vault before the tenant backend binds. Migration
verifies an existing local value, writes durably before deleting the old current record, and refuses
conflicting or corrupt data. Tenant credentials retain their existing backend and scope.

### Removed components and retired options

- **Mac and Windows run the thin client only.** aimee proper (server, KB, CLI build) is Linux-only
  and its build refuses other systems. Point Mac and Windows clients at a Linux server.
- **`aimee-gateway` is gone,** with its systemd units and the `send_message` MCP tool. Stop and
  disable `aimee-gateway.service` before upgrading, then remove its unit file and any installed
  `aimee-gateway` binary; the build no longer produces it.
- **Retired config options:** `cross_verify`, `verify_cmd`, `verify_role`, `verify_prompt`,
  `skills_eval_gate_enabled`, `skills_eval_threshold` and `delegate_sandbox_require_isolation`.
  Nothing read them: delegate cross-verification and the skill-change evaluation gate went with the
  retired native layers, and delegate isolation is unconditional. An existing `aimee.yaml` that sets
  them still loads; the values are ignored and no longer reported, and `aimee config set` refuses
  them as retired. Remove them at your convenience.

Historical upgrade instructions below describe the earlier 0.4.0 transition, including its former
embedded-KB topology. For a current installation, use the topology and storage procedure above. The intended 0.3.0
release was published between that historical comparison baseline and 0.4.0.

## Historical upgrade from v0.2.192 to 0.4.0


There is no route back. 0.4.0 rewrites storage, credentials, and remote identity, and a 0.2 server
will not read what it leaves behind. Your backup is the rollback plan; there is no downgrade
command. Take the backup before step one, not after the first thing goes wrong.

Read [What's new](WHATS_NEW.md) first. This cycle changes deployment, storage, credentials, remote
identity, workflows, and removed commands.

Do not install from the `v0.2.196` tag. It was promoted in error part-way through this cycle and is
not a release; an installation from it is an untested mid-cycle build missing the fixes listed under
[If you installed from a mid-cycle tag](WHATS_NEW.md#if-you-installed-from-a-mid-cycle-tag).
Several of those are cases where a fresh install came up healthy and silently did nothing useful.

## Do all of this before you touch the running deployment

1. Stop starting new workflows and wait for active writes to finish.
2. Run `aimee audit checkpoint` and `aimee audit verify`.
3. Dump DB1 with `pg_dump`; it includes workflow rows. Also back up the server config directory,
   vault custody, TLS state, and audit witness material.
4. Dump DB2 with `pg_dump` or the KB export helper.
5. Export old `work_queue` rows if you need them; the upgrade removes those tables.
6. Record current compose files, image digests, environment, external endpoints, and volume names.

Use database-native consistent dumps. Copying a live database data file is not a backup.

## The combined image is gone, and the new stack will not adopt your old database

- Replace `aimee-combined` with the managed server or split stack.
- Both roles use the PostgreSQL module and the separate Compose database service.
- The new compose topology does not import an older sibling PostgreSQL volume.
- Restore the old database into the separate service, or configure matching runtime and
  migration profiles for the existing cluster. `AIMEE_DB2_URL` is no longer consumed.
- Never use `docker compose down -v` until the new database has been verified and the backup has
  been restored in a clean test.

## Credentials move into the vault, and clients re-enrol

- Move agent keys and OAuth tokens into the server vault.
- Remove legacy client plaintext only after a successful provider probe.
- Re-enroll each thin client. Verify the server fingerprint before accepting the pin.
- Confirm the first wizard owner completed its certificate-bound enrollment. Give each additional
  user the required remote-write grant. The old global `remote_writes` value authorizes nothing.
- Review mTLS revocation, org catalogs, budgets, rate limits, and egress policy.

## This upgrade is one-way, by design

0.4.0 does not preserve backwards compatibility, and that includes the image itself: once a server
volume has been booted by this release, an older image will not start on it again. It crash-loops
with:

```
[webchat] ERROR: browser UI requires a complete first-boot login sealed in Vault
```

Older images gate startup on `aimee-server --webchat-vault-check`, which wants the vault to hold a
webchat login: the sealed `AIMEE_WEBCHAT_USER`/`AIMEE_WEBCHAT_PASSWORD` pair, or one of the
`legacy_primary` / `legacy_hashes` / `accounts` records. This release holds none of them on purpose:
PAM owns the accounts and the first-boot password is never sealed (see below). There is nothing for
the old check to find, and adding something for it to find would mean persisting a password this
release deliberately does not keep.

Plan accordingly rather than treating the image tag as a rollback: keep the backups from *Before*,
and restore a pre-upgrade volume if you need to go back.

## Browser logins become PAM accounts

The dashboard now authenticates against local PAM rather than credentials held in the server vault.
A host password is not one of aimee's own secrets; keeping it in the vault built a second identity
system beside the PAM and OIDC the KB already implements.

On upgrade, the first-boot pair (`AIMEE_WEBCHAT_USER`/`AIMEE_WEBCHAT_PASSWORD`, or the generated
one) is provisioned as a real system account in the `aimee-webchat` group. Logins are no longer
sealed into the vault, and the shadow verifiers behind them are no longer erased.

**Check this before upgrading.** An appliance that already ran an image which migrated
`webchat/logins` into the vault is in a state this upgrade cannot repair by itself: that migration
sealed the verifiers into the vault's `legacy_hashes` record and then erased them from
`/etc/shadow`. Those accounts therefore have no PAM credential to restore, and only the first-boot
pair is provisioned. Any dashboard account created through the wizard on such an appliance (the
account named in `webchat/bootstrap-replaced`) must be recreated after upgrading.

To tell whether you are affected:

```bash
docker exec <server> sh -c 'ls /var/lib/aimee/webchat/'
```

`bootstrap-replaced` present with no `logins` beside it means the vault migration ran. Sign in with
the first-boot pair after upgrading and recreate the wizard account. If neither credential is
available, provision one directly:

```bash
docker exec <server> sh -c 'useradd --system --no-create-home --shell /usr/sbin/nologin \
  --gid aimee-webchat <name> && passwd <name>'
```

## Restore remote writes

The shared bearer is read-only after this upgrade. The first wizard owner receives an explicit
certificate-bound `full` grant during enrollment. Additional remote users need KB-signed identities
and exact subject grants. `aimee.api.remote_writes=data|full` remains parsed, warns at startup, and
increments `remote_writes.global_ignored`; it does not authorize a user write.

Re-run the managed wizard and use the summary's Deploy action to create the default team, server
workload identity, signed generation-1 JWKS, and root-owned public trust volume.
The one-shot authority image remains separate from the ordinary KB/server
images, and the server mounts only its public output read-only.

For a split or operator-managed authority, configure the server explicitly with
`AIMEE_SERVER_ID`, `AIMEE_SERVER_TEAM_ID`,
`AIMEE_SERVER_MGMT_JWKS_TRUST_BUNDLE`, and the one-time `AIMEE_KB_CONN`
enrollment string. A complete explicit packet wins over managed enrollment;
partial packets fail closed. Missing team configuration returns
`no_team_configured`; missing or stale signing trust fails closed. The shipped
server Compose file retains the read-only operator mount at
`${AIMEE_SERVER_MANAGEMENT_DIR:-./server-management}:/run/aimee/management:ro`.

For that explicit split path, create the first team through its private
PostgreSQL socket:

```bash
KB_CONTAINER=$(docker ps --filter label=com.docker.compose.project=aimee \
  --filter label=com.docker.compose.service=aimee-kb --format '{{.ID}}')
docker exec \
  "$KB_CONTAINER" aimee-kb team create default
```

Enroll the server into the returned team, finalize the matching `kb_server_registry` row, publish
the signed JWKS, and install the exported public bundle as `root:root 0644` under
`server-management/jwks-trust-bundle.json`. The container runs as UID 1000, so a root-owned
`0600` bundle cannot be read. The loader still rejects symlinks, extra hard links, a non-root
owner, and all group/world write bits.

Put all four values in `.env`, recreate the server container, and restart it once after the KB is
ready. Successful enrollment atomically saves the mTLS certificate and private key at
`$AIMEE_HOME/kb-client-identity.json` with owner-only mode `0600`. It does not save the one-time
token, and it validates the stored identity against the connection string's CA pin on every restart.
Startup logs name the missing input when a deployment remains read-only.

Each Aimee mTLS identity must now carry exactly one extended-key-usage role: `serverAuth` for a
listener or `clientAuth` for an outbound peer. Certificates with no EKU, `anyExtendedKeyUsage`, or
both roles are rejected. Reissue any older broad-purpose certificate before upgrading. Keep every
connection pair on distinct key material and rotate each pair independently; in particular,
aimee-server's thinclient-facing server certificate must not be reused as its KB client identity.

Stage this upgrade by issuing both role-specific identities before switching the new binaries over.
Keep the previous certificate/key bundles intact until both new handshakes and one authenticated
request have succeeded. A rollback restores each old certificate and its matching private key as a
pair; do not move either new identity into the other role to make a rollback connect. The new release
fails closed when the counterpart identity is absent, so partial certificate installation is a
startup/configuration error rather than a bearer-only fallback.

Every networked Aimee hop now applies three independent checks on ordinary requests: the verified
pair-specific mTLS identity, the current rotating connection bearer, and an enrolled application
identity. On server-to-KB traffic these are configured with `AIMEE_KB_CLIENT_BEARER_TOKEN` plus
either `AIMEE_KB_CLIENT_OIDC_TOKEN`, the
`AIMEE_KB_CLIENT_PAM_USERNAME`/`AIMEE_KB_CLIENT_PAM_PASSWORD` pair, or the managed stack's distinct
`AIMEE_KB_SERVICE_IDENTITY_TOKEN`. The managed token has the canonical
`scope:service:aimee-server:<secret>` form and must be sealed into both the server and KB Vaults;
the wizard does this automatically and rotates it independently from the connection bearer. OIDC
mode does not fall back to the managed token or PAM when its federation is unavailable. On
thinclient-to-server content traffic, a caller identity
JWT occupies `Authorization` while the independent rotating connection bearer is carried in
`x-api-key`; a verified client certificate no longer bypasses that bearer check.

The same managed identity one-shot enrolls the `aimee-server` application identity and the
appliance administrator into the owner's default KB team. This enrollment is idempotent across
redeploys. Additional host accounts are not silently granted shared knowledge access; an operator
must add their explicit KB team membership before their content reads can resolve.

Those server-to-KB values are first-boot inputs: bootstrap seals them into Vault, removes them from
the process environment, and the client reads the current Vault values for every request so bearer,
managed-service-token, OIDC-token, and PAM-password rotation takes effect on an existing pooled TLS
connection.
Changing `AIMEE_KB_CLIENT_PAM_USERNAME` is an identity migration, not password rotation: provision
that PAM account on the KB and rotate the matching `service:<name>` certificate enrollment in the
same staged change.

Caller context is distinct from those service-connection checks. A KB-signed OIDC caller token is
forwarded unchanged and cryptographically verified again by aimee-kb with token type, issuer,
server audience, team and certificate-bound JWKS pinned. A host/PAM caller is asserted by the
triple-authenticated aimee-server channel. This is the explicit compromise: a compromised server can
name a host account, but it cannot forge an OIDC caller, and it cannot grant either caller a team or
project because membership remains KB-owned and is intersected with the enrolled server scope. A new
per-request mint would ask the KB to trust the same host assertion at mint time, so it would add a
round trip and audit artefact without changing that authority.

The local CLI remains on the OS-authenticated Unix-socket boundary and is resolved to its host
account before any KB content request; an unresolved uid is refused. Physical host takeover is not a
separate Aimee protocol threat. Browser and MCP identity continue to terminate at aimee-server and
use the same server-to-KB path. Caller-less ingest, re-embed, curator and code-index work uses a
closed-name, project-bound maintenance scope. Durable queues are read only far enough to claim work
and learn its project; content transactions then admit only that project's attributed rows and end
before any embedder, model, or sidecar call. The scope does not impersonate a user or add a network
credential. This release declares the content readers ready after live two-user/two-team coverage,
but applying the schema does not enable content RLS.

The attribution is deliberately numeric and explicit because tenancy-project names are unique only
inside a team. On the KB host, list the tenancy project ids and bind each existing code-index project
that owns documents or file-index rows:

```bash
aimee-kb project list [team-id]
aimee-kb project attribute <code-index-project> <kb-project-id>
```

Re-running `project attribute` replaces the prior binding atomically. It is an org-admin operation;
both exact projects must already exist, and no name-based fallback is attempted.

Before enabling, the following query must return no rows. Embeddings must agree with their owning
chunk, regions and table cells inherit through their foreign-key chain, and assets must still have a
matching document. If pgvector is intentionally unavailable, omit the two embedding arms because
those optional relations do not exist.

```bash
psql "$AIMEE_STORE_URL" -c "
  SELECT 'kb_documents' AS source, d.project, count(*) AS rows
    FROM kb_documents d LEFT JOIN projects p ON p.name=d.project
   WHERE p.kb_project IS NULL GROUP BY d.project
  UNION ALL
  SELECT 'kb_file_index', f.project, count(*)
    FROM kb_file_index f LEFT JOIN projects p ON p.name=f.project
   WHERE p.kb_project IS NULL GROUP BY f.project
  UNION ALL
  SELECT 'kb_embeddings', e.project, count(*)
    FROM kb_embeddings e
    LEFT JOIN kb_documents d ON d.id=e.point_id AND d.project=e.project
    LEFT JOIN projects p ON p.name=d.project
   WHERE p.kb_project IS NULL GROUP BY e.project
  UNION ALL
  SELECT 'kb_pdf_embeddings', e.project, count(*)
    FROM kb_pdf_embeddings e
    LEFT JOIN kb_documents d ON d.id=e.point_id AND d.project=e.project
    LEFT JOIN projects p ON p.name=d.project
   WHERE p.kb_project IS NULL GROUP BY e.project
  UNION ALL
  SELECT 'kb_doc_regions', coalesce(d.project,'<missing chunk>'), count(*)
    FROM kb_doc_regions r LEFT JOIN kb_documents d ON d.id=r.chunk_id
    LEFT JOIN projects p ON p.name=d.project
   WHERE p.kb_project IS NULL GROUP BY d.project
  UNION ALL
  SELECT 'kb_table_cells',
         coalesce(d.project,CASE WHEN r.id IS NULL THEN '<missing region>' ELSE '<missing chunk>' END),
         count(*)
    FROM kb_table_cells c LEFT JOIN kb_doc_regions r ON r.id=c.region_id
    LEFT JOIN kb_documents d ON d.id=r.chunk_id LEFT JOIN projects p ON p.name=d.project
   WHERE p.kb_project IS NULL
   GROUP BY coalesce(d.project,
                     CASE WHEN r.id IS NULL THEN '<missing region>' ELSE '<missing chunk>' END)
  UNION ALL
  SELECT 'kb_doc_assets', a.project, count(*)
    FROM kb_doc_assets a
    LEFT JOIN kb_documents d ON d.project=a.project AND d.generation=a.generation
                            AND d.file_path=a.document_key
    LEFT JOIN projects p ON p.name=d.project
   WHERE p.kb_project IS NULL GROUP BY a.project;"
```

Then enable the policies as a deliberate operator act:

```bash
psql "$AIMEE_STORE_URL" -c "select kb_content_scope_enable();"
```

The function refuses unless the release readiness marker is present and every content-bearing
project and child row is attributed consistently. It atomically enables documents, file index,
general/PDF embeddings, document regions, table cells, and document assets. To roll back enforcement
without changing attribution, call
`select kb_content_scope_disable();`.

Re-run `kb_content_scope_enable()` after this upgrade even when document/file-index scope was already
enabled. The call is idempotent and brings the newly covered vector and structured-document tables
under the same operator-controlled switch.

Grants are keyed by server, team, and exact authenticated subject:

| Subject | Form |
| --- | --- |
| PAM user | `alice` |
| OIDC user | `oidc:<percent-encoded-issuer>:<sub>` |
| mTLS identity | `cert:<issuer>:<serial>` |
| local single-org operator | `owner` |

Grants are administered **against aimee-kb**, not through aimee-server. The
server used to proxy this over its local Unix socket; that proxy was removed,
because proxying it meant aimee-server holding an administrative identity on
aimee-kb, which a single-tenant data-plane service should not have. Server-side dispatch went with
it and no longer works. Legacy `aimee kb grant …` grammar may still appear in generated help, but
it is not an administrative transport.

```bash
# on aimee-kb, as a principal with admin or team-lead authority IN the target team
POST /v1/write-tier-grants/set     {"server_id": "...", "team_id": N,
                                    "subject": "...", "tier": "data"}
POST /v1/write-tier-grants/revoke  {"server_id": "...", "team_id": N, "subject": "..."}
GET  /v1/write-tier-grants?server_id=...&team_id=N[&include_revoked=1][&subject=...]
```

The acting identity comes from authentication, never from the request body, and
the DB layer's `SECURITY DEFINER` check is the authority. A caller that is not a
member of the named team is refused with exactly that reason; the `(server,
team)` pair must also be registered.

`data` permits memory, document, and index writes. `full` also permits agent, delegate, runner, and
workspace control. The first grant uses the local `owner` operator context with team `0`; the
command's `--team` still names the target team. Interactive users obtain their write identity by
the KB's configured PAM or OIDC login. Give unattended callers separate service subjects.

Common refusal reasons are `absent`, `invalid`, `unknown_kid`, `wrong_team`,
`no_team_configured`, `replay`, and `replay_unavailable`. Use the structured `403`, request ID, and
server log. A grant for the wrong spelling is a grant for nobody.

## The embedder and synthesis settings are renamed, with no aliases

Every setting naming the embedder or the synthesis model changed name. There is no
alias: an old name is simply not read. A deployment that upgrades without editing its
environment and `aimee.yaml` therefore reads as having no embedder configured, and
**the KB refuses to start** rather than coming up without one. Synthesis goes idle,
which is a supported state and does not stop anything.

Earlier builds in this cycle did fall back to a builtin lexical embedder here, so the
KB came up healthy and answered searches with keyword matching while the renamed
settings sat unread. That fallback is gone precisely because nothing errored.

| Old | New |
| --- | --- |
| `AIMEE_EMBEDDER_URL`, config `embedding_endpoint` | `EMBEDDER_URL` / `embedder_url` |
| `AIMEE_EMBEDDING_DIM`, config `embedding_dim` | `EMBEDDER_DIMS` / `embedder_dims` |
| config `embedding_model` | `EMBEDDER_MODEL` / `embedder_model` |
| config `embedding_command` | `embedder_command` |
| `AIMEE_LLM_URL`, `LLM_ENDPOINT`, config `llm_synth_endpoint` | `SYNTHESIS_ENDPOINT` / `synthesis_endpoint` |
| `LLM_MODEL`, `AIMEE_LLM_MODEL`, config `llm_synth_model` | `SYNTHESIS_MODEL` / `synthesis_model` |
| `AIMEE_LLM_AUTH_TOKEN`, `LLM_API_KEY` | `SYNTHESIS_API_KEY` / `synthesis_api_key` |
| `AIMEE_LLM_AUTH_REQUIRED` | `SYNTHESIS_AUTH_REQUIRED` |

**This applies to `aimee.yaml` as well as the environment.** The config file used
the `embedding_*` spelling while the code had already moved on, so the file and the
setting could disagree. They are one name now, which means the old file keys are
dead: re-set them.

Deleted outright, because role placement and model-specific synthesis sidecars replace the generic
container controls: `llm_embed_backend`,
`llm_synth_backend`, `llm_synth_host`, `llm_synth_gpu`, `llm_synth_tier`,
`AIMEE_LLM_SYNTH_MODE`, `AIMEE_LLM_SYNTH_URL`, `AIMEE_LLM_SYNTH_TIER`. A config
still carrying `kb.curator.tier_b.*` is not an error: the key is ignored and
rewriting the file drops it.

**Check before upgrading**: `aimee config get embedder_model` returns the embedder you
mean to keep, under its new name. If it is empty, the KB will not start. Afterwards,
`aimee config get synthesis_endpoint` should also return what you expect.

## One synthesis role, and thinking is now a setting

Tier-A and Tier-B are gone. Every curator stage resolves the same provider, because
measurement did not support running a cheaper model on the mechanical stages. If you
configured a second provider under `tier_b.*`, that provider is no longer used.
Move it to `provider.*` if it is the one you want.

The split had a second effect that is worth knowing you no longer have: the
reasoning stages deliberately REFUSED the environment endpoint, so a deployment
configured only that way ran extraction and left synthesis idle. One endpoint under
one name cannot do that.

Thinking used to be implied by the stage, suppressed for the mechanical stages
because a reasoning pass can consume the output budget and truncate the answer. It
is now one global, user-settable switch, `synthesis_thinking`, **default on**. Turn
it off only if you point synthesis at a model that reasons past its output cap
without answering; `MF_LLM_OUT_CAP` bounds the damage either way.

## Choosing an aimee-kb image is a one-way door

There are three `aimee-kb` images, on one axis: the embedder. Its weights are baked,
so which embedder a deployment runs is decided by the tag it pulls:

| image | embedder | size |
| --- | --- | --- |
| `aimee-kb` | none; `EMBEDDER_URL` required | 373 MB |
| `aimee-kb-a25m` | bekko-a25m, 384-dim | 1.95 GB |
| `aimee-kb-nomic` | nomic-v2, 768-dim | 3.34 GB |

**The embedder axis cannot be changed after the KB has embedded anything.** DB2
records the vector-column width and refuses to start when the embedder cannot produce
it, so moving between a 384-dim and a 768-dim image means re-embedding the whole
corpus. Choose before you ingest. An external embedder (`EMBEDDER_URL`) may be any
width up to 4000, the DB2 column ceiling, not 4096, and the `aimee-kb` tag exists for
exactly that case: it carries neither PyTorch nor weights.

**A v0.2 corpus is usually neither 384 nor 768.** The 0.2 default was 1024, so a
corpus carried across on its existing `AIMEE_DB2_URL` matches no bundled image. The KB
refuses to start and says so:

```text
aimee: db2_init: embedder serves 384-dimension vectors but this corpus is recorded at
1024. Every write would be refused by the vector columns.
```

Check before you upgrade, so this is a decision rather than a surprise:

```bash
psql "$AIMEE_STORE_URL" -tAc \
  "select value from kb_meta where key='schema_embedding_dim'"
```

Two ways forward, and they are not equivalent: point `EMBEDDER_URL` at an embedder of
the recorded width and keep the corpus, or re-embed at a bundled width and lose nothing
but the time. Follow [Change the KB embedder](runbooks/change-embedder.md).

**Synthesis is no longer an axis here.** It was, which is why earlier drafts of this
page described six tags. It is now its own image deployed beside the kb, so the
matrix collapsed to the embedder alone:

| image | model |
| --- | --- |
| `aimee-llm-e2b` | gemma-4-E2B-it |
| `aimee-llm-e4b` | gemma-4-E4B-it |

If you are upgrading from an `aimee-kb-llm-*` or `aimee-kb-nomic-llm-*` tag, those no
longer exist. Pull the matching embedder-only kb image and deploy the sidecar beside
it: `aimee-kb-llm-e4b` becomes `aimee-kb-a25m` plus `aimee-llm-e4b`. The kb reaches
the sidecar over mutual TLS, using an identity the kb itself issues at startup, so
deploy the kb first.

Unlike the embedder, the synthesis choice is reversible: the sidecar holds no data, so
switching models or removing it entirely leaves the corpus untouched.

Bundling llama.cpp means this project pins it, rather than inheriting upstream's image
and its CVE fixes. `LLAMACPP_VERSION` in `Dockerfile.llm` is the single pin and needs
deliberate bumping.

## Bundled synthesis weights are baked into the image

The weights ship inside the `aimee-llm-*` images, at a quant chosen per model:
7.46 GB for E4B at UD-Q6_K_XL, 2.62 GB for E2B at qat-UD-Q4_K_XL. The container downloads nothing at any point: an image either has its model
or it does not, and `docker pull` is the one download, with the registry's retry and
resume behind it.

Budget for that in the image pull and in disk, not in a first-start delay. A `*-llm`
image is several gigabytes larger than the plain one, and an image upgrade re-pulls
the layer carrying the weights. Nothing lands on `$AIMEE_HOME`, so a volume wipe does
not cost you the model.

Leave `SYNTHESIS_ENDPOINT` empty for a bundled model. The container starts
llama-server against the baked file and points synthesis at loopback itself; a value
you write there points synthesis somewhere else and the bundled model is not loaded.

## What is gone, and what replaces it

- `aimee chat`
- `aimee work` and its routes/tools/tables
- `aimee migrate v2`
- generic `/v1/rpc`
- the combined image
- KB Unix-socket autostart
- per-session credential push

Update scripts to use named `/v1` routes, workflows/jobs, and browser/MCP/ACP/API chat surfaces.

## Verify these before you call the upgrade done

```bash
aimee remote status
aimee status
aimee kb status
aimee audit verify
aimee memory store upgrade-smoke "write ok"
aimee memory search "write ok"
```

Then:

- ingest one small source tree and check caller lookup;
- run one delegate probe and read its audit row;
- validate a workflow and inspect the Go workflow service;
- verify capture files are created and the event-bus drop counter is zero;
- restart the stack once and confirm active state recovers cleanly;
- restore the backup into a disposable deployment.

Keep the old volumes read-only until these checks pass.
