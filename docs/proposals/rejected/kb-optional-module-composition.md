# KB-optional deployment through module composition

- **State:** rejected
- **Rejected:** 2026-12-11

## Rejection rationale (2026-12-11)

This proposal is already implemented and shipped (since the 0.4.2 release; the repository is now past 0.4.6), and its target architecture is documented as live system truth:

- **Unified image & immutable role identity:** `server-go/modules/server/role.go` (principal `34`) and `server-go/modules/kb/role.go` (principal `35`, event `13057`) compose the Server and KB roles from the same application image, persisting an immutable first-boot `instance-identity.json` and rejecting conflicting roles on the event bus (`docs/modules/server.md`, `docs/modules/kb.md`, `docs/ARCHITECTURE.md`).
- **Shared memory & PostgreSQL modules:** Both Server and KB compositions deploy the same Go `memory` and `postgres` modules (`server-go/modules/memory/`, `server-go/modules/postgres/`) with independent databases, local Vaults, and model identities (`docs/modules/postgres.md`, `docs/SERVER_AND_KB.md`).
- **Standalone KB-optional Server:** A standalone Server boots, stores personal memory/vectors, and runs local embedding and optional synthesis without any KB container, endpoint, or identity provisioner; configuring a remote KB adds shared-knowledge access without fallback (`docs/ARCHITECTURE.md`).
- **Opt-in Vault-backed LUKS2 storage:** Ordinary Docker storage is the default, and explicit LUKS2 overlays (`compose.luks.yaml`, `compose.kb.luks.yaml`, `AIMEE_POSTGRES_STORAGE=luks`) provide Vault-unlocked encrypted PostgreSQL volumes (`docs/DEPLOYMENT.md`, `docs/validation/release-0.4.2-unified-2026-09-07.md`).

## Original summary

Proposed shipping one unified application image with immutable first-boot Server or KB role identity via Go composition modules, shared `memory` and `postgres` modules, standalone Server operation without requiring a KB, and Vault-backed LUKS2 PostgreSQL storage encryption.
