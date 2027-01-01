# Remote session start: workspace context residual

- **State:** done (archived 2027-01-01; implemented `server-go/modules/workspace/session_context.go` + `session_context_test.go` (bounded versioned client convention discovery refusing symlinks/traversal/binary files, server-side schema validation, truncation, secret redaction, provenance stamping, and absent-repo/legacy-client/remote-only tests).)

**Archived parent:** [`remote-first-session-start.md`](../done/remote-first-session-start.md)

## Remaining deliverables

- Discover the supported workspace conventions on the client and send a bounded, versioned context payload.
- Define server-side schema validation, truncation, redaction, and provenance.
- Remove obsolete compatibility fields after a migration window.
- Test absent repositories, large workspaces, hostile files, old clients, and remote-only operation.
