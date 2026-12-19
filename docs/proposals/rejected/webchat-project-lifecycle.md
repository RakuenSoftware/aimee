# Proposal: webchat project lifecycle: org-scoped clones and true delete/purge

- **State:** rejected
- **Author:** JBailes
- **Date:** 2026-07-14
- **Updated for current system:** 2026-12-11

## Rejection rationale (2026-12-11)

All three slices of this proposal were **already implemented and shipped**, and its cross-service KB purge coupling was subsequently superseded by the single-tenant Server / multi-tenant KB ownership boundary:

- **Slice 1 (org-scoped clone layout, `ws_scope_project_ref_valid`, two-level listing):** merged in PR #1335 (`114c661a2`). Live in `src/modules/workspace/workspace_scope.c` (`ws_scope_project_ref_valid`), `src/modules/git/git_project.c`, `src/server/ws_registry.c`, and `src/server/server_code_index.c`.
- **Slice 2 (delete/purge routes and generation-fenced KB purge):** merged in PR #1341 (`0665bbb7b`, `b80540d8b`). Live in `src/server/server_http_routes_git.c` (`rh_workspace_projects_delete`, `POST /v1/workspace/projects/delete`), `runtime-web/git.go` (`handleGitProjectDelete`, `POST /api/git/projects/delete`), `src/modules/kb/c/kb_runtime_state.c`, and `src/tests/test_kb_http_routes.c` (`POST /v1/maintenance/purge-project` with live-fence 409 and takeover coverage).
- **Slice 3 (GUI org grouping and typed-confirm delete):** merged in PR #1341 (`4a914b2cf`, `b80540d8b`). Live in `frontend/src/pages/Projects.tsx`.
- **Architectural supersession on Server→KB delete coupling:** commit `8c037e922` ("Single-tenant aimee-server, and confine scoped kb credentials (#2260)") intentionally decoupled `rh_workspace_projects_delete` (`src/server/server_http_routes_git.c:883-888`) from invoking multi-tenant `aimee-kb` purge; project deletion is local to the server's own clone and state, while KB maintenance purge remains a separate KB-side administrative surface.

## Original context and summary

- **Original state:** PENDING (rev 6, three ordered slices).
- **Problem:** The webchat GUI could clone repositories into a flat per-webuser directory (causing org collisions when two orgs shared a repo basename) and had no project-delete or KB-purge surface.
- **Delivered design:** Introduced `<org>/<repo>` project refs validated by `ws_scope_project_ref_valid`, atomic fd-relative clone publication with canonical-remote sidecars, `POST /v1/workspace/projects/delete` + `POST /api/git/projects/delete`, KB `POST /v1/maintenance/purge-project` with generation fencing, and org-grouped Projects UI with typed-ref confirmation.
