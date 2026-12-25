/* client_session_worktree.h: thin-client session-id rendezvous.
 *
 * Publishes the host-assigned session id under <home>/session-ppid-<pid> so
 * every process belonging to one client session (hooks, `aimee mcp-serve`)
 * agrees on the same session id. Client-side git worktree provisioning and
 * path routing have been removed — worktree isolation belongs to the server
 * (delegates / WFE) or to the host client's own native worktree support.
 */
#ifndef DEC_CLIENT_SESSION_WORKTREE_H
#define DEC_CLIENT_SESSION_WORKTREE_H 1

/* Publish the HOST-assigned session id under <home>/session-ppid-<pid> so the
 * session's other processes resolve the same one. Written for the caller's
 * parent AND, on Linux, for the host process found by walking up to it -- a
 * hook whose command carries an env assignment runs under a shell and so is a
 * grandchild, while `aimee mcp serve` is a direct child of the host. Returns 0
 * if at least one rendezvous file was written, -1 on unusable input. */
int client_session_id_publish(const char *sid, const char *home);

#endif /* DEC_CLIENT_SESSION_WORKTREE_H */
