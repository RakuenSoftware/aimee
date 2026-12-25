# Proposal: the server serves its own thin client

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Owns:** the distribution edge for the thin-client **binary** — how a client obtains a build matched to the Runtime it talks to, and the cryptographic trust model under which a client may replace its own executable.
- **Consumes (does not redefine):** the server-driven CLI manifest ([`server-driven-thin-client.md`](server-driven-thin-client.md)); the existing self-update machinery (`src/cli/cmd_self_update.c`, `update_mode`); the transport and principal classes of [`mtls-client-identity.md`](../done/mtls-client-identity.md).
- **Author:** JBailes
- **Date:** 2026-08-08

## Thesis

A thin client and its Runtime are a 1:1 pair whose halves are often upgraded on different schedules. Even as [`server-driven-thin-client.md`](server-driven-thin-client.md) reduces routine skew via `GET /v1/cli/manifest`, transport/wire upgrades and client-local changes still require delivering a matching `aimee` binary. Today `/usr/local/bin/aimee` already sits inside the server container image stamped with the exact server version, yet nothing serves it to outdated clients.

## Delivered preconditions vs. current gap

Two of three preconditions are already landed:

1. **Detection (landed, PR #2417):** Drift detection compares `commit_time` from `server.info` and warns at session start.
2. **Obtainability (landed, PR #2418):** CI publishes Linux thin-client binaries on the same cadence as server images.
3. **Delivery + cryptographic trust (pending — this proposal):** Neither `GET /v1/client/manifest`, `GET /v1/client/download`, `aimee self-update --from-server`, nor key-based release signing exists yet (`src/cli/cmd_self_update.c` currently verifies only a keyless SHA-256 from the GitHub API).

## Security invariant: the server is a transport, never a signing authority

A server that hands its clients executables would become remote code execution by design if clients trusted the server's word alone. Therefore:

- **The bundle is signed in CI** with a protected release-signing key the Runtime never holds.
- **The client verifies against a compiled-in trusted public key set** before inspecting digests or replacing its binary.
- A compromised Runtime can withhold or delay updates (DoS), never forge an executable. **Automatic replacement (P3) is strictly blocked on CI release signing and must not ship without it.**

## Design decisions

1. **Serve what the image carries (C `/v1` HTTP surface):**
   - `GET /v1/client/manifest` returns `{version, commit_time, platforms: {<asset>: {sha256, size}}, signature}`.
   - `GET /v1/client/download?platform=<asset>` streams the matched binary bytes from the server image.
   - Under the Module Doctrine (`docs/ARCHITECTURE.md`), C owns the `/v1` HTTP streaming endpoints (`src/server/server_http_routes.c`), while any manifest/policy validation metadata stays declarative or in Go.
2. **Signature before digest before exec:** Verify the manifest signature against the compiled-in public key set, then verify the downloaded artifact's SHA-256 against the signed manifest, then execute the staged binary to confirm it reports the expected version before atomic swap. Any failure aborts leaving the installed binary untouched.
3. **Monotonicity:** Refuse any binary whose `commit_time` is older than the running client's to prevent downgrade attacks.
4. **Never escalate privileges:** If the install path is not writable by the invoking user, print the manual instruction and exit without prompting for elevation.
5. **Separable stages:**
   - **P2 (`aimee self-update --from-server`):** Explicit user-invoked download and verification against the server manifest.
   - **P3 (automatic under `update_mode: apply`):** Opt-in, non-default automatic replacement, gated strictly on CI release signing.
6. **Platform honesty:** Advertise only platforms actually present in the image; a macOS or Windows client against a Linux server image receives an explicit "no artifact for your platform" response pointing to the release channel.

## Non-goals

- Replacing tagged GitHub releases for platforms the server image does not carry.
- Runtime command/capability discovery (owned by [`server-driven-thin-client.md`](server-driven-thin-client.md) and [`runtime-control-product-boundary-residual.md`](runtime-control-product-boundary-residual.md); the superseded draft [`thin-client-capability-advertisement.md`](../rejected/thin-client-capability-advertisement.md) is retired).
- Server self-update.

## Open questions

1. **Signing key custody:** Keep the release-signing key in a protected CI environment mirroring the release gate so arbitrary PR jobs cannot sign client binaries.
2. **Key rotation:** Ship a small compiled-in trusted key set so key rotation uses a release overlap window.
3. **Floating `:testing` channel policy:** Decide whether automatic `update_mode: apply` is allowed on `:testing` or restricted to tagged releases by default.

## Acceptance criteria

- `GET /v1/client/manifest` and `GET /v1/client/download?platform=<asset>` are registered in `src/server/server_http_routes.c` and documented in `api/openapi-server-v1.yaml`.
- `aimee self-update --from-server` (`src/cli/cmd_self_update.c`) downloads, verifies signature -> SHA-256 -> self-reported version, and atomically replaces the client binary in one command.
- Automated tests (mutation-verified so removing any check fails the test) prove fail-closed refusal on:
  - invalid or missing manifest signature;
  - SHA-256 digest mismatch;
  - older `commit_time` (downgrade attempt); and
  - non-writable install path (no privilege escalation).
- A macOS or Windows client querying a Linux server image receives an explicit platform-unavailable response directing it to the release channel.
