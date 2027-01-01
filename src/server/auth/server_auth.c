#include "../host_original_text.h"
/* server_auth.c: authentication, capability tokens, and per-method capability checks */
#include "aimee.h"
#include "db1_client/db1.h"
#include "server.h"
#include "log.h"
#include "platform_process.h"
#include "cJSON.h"
#include "json_fluent.h" /* jo_ok */
#include <aimee/translation/aimee_frontend.h>
#include "aimee_sha256.h"
#include "db1_client/primary_sessions.h"
#include "request_context.h" /* request_context_caller_subject: the account ingress proved */
#include <aimee/core/connection/auth.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* --- Declarative method-to-capability registry --- */

/* Exact matches are checked first, then prefix matches (trailing '*').
 * Order within each group matters: first match wins for prefixes.
 * memory.store must appear before memory.* to get the correct capability. */
const method_policy_t method_registry[] = {
    /* No capability required */
    {"server.info", 0, "server information"},
    {"server.health", 0, "server health check"},
    {"api.status", CAP_SESSION_READ, "public /v1 API status"},
    {"api.enable", CAP_SESSION_ADMIN, "enable public /v1 API listener"},
    {"api.rotate_bearer", CAP_SESSION_ADMIN, "rotate the public /v1 API bearer"},
    {"api.enroll_bearer", CAP_SESSION_ADMIN, "add a /v1 API bearer without revoking existing ones"},
    {"api.disable", CAP_SESSION_ADMIN, "disable public /v1 API listener"},
    {"init.run", CAP_TOOL_EXECUTE, "initialize local stores"},
    {"launch.run", CAP_TOOL_EXECUTE, "launch session"},
    {"hud.status", CAP_SESSION_READ, "HUD status"},
    {"model.*", CAP_DELEGATE, "model roster configuration"},
    {"webchat.*", CAP_DASHBOARD_READ, "webchat client operation"},
    {"auth", 0, "authenticate"},
    /* Hooks */
    {"hooks.pre", CAP_TOOL_EXECUTE, "pre-tool hook"},
    {"hooks.post", CAP_TOOL_EXECUTE, "post-tool hook"},
    {"hooks.session_start", CAP_TOOL_EXECUTE, "session-start hook"},
    {"hooks.session_end", CAP_TOOL_EXECUTE, "session-end hook"},
    /* Sessions (prefix) */
    {"session.*", CAP_SESSION_READ, "session operation"},
    {"trajectory.export", CAP_SESSION_READ, "trajectory export"},
    {"trajectory.batch", CAP_DELEGATE, "trajectory batch generation"},
    /* Memory (exact before prefix) */
    {"memory.hygiene", CAP_MEMORY_WRITE, "inspect scoped hygiene and queue review proposals"},
    {"task.projection", CAP_MEMORY_WRITE,
     "operate on owned disposable task state and promotion drafts"},
    {"memory.store", CAP_MEMORY_WRITE, "store memory"},
    {"memory.protected-intake", CAP_MEMORY_WRITE, "submit protected human input"},
    /* Destructive: hard-deletes the row and its provenance, and the audit event
     * carries only the id — the content is not recoverable afterwards. Graded
     * memory:admin, not memory:write, for the same reason rules.delete is graded
     * rules:admin below: writing and destroying are different privileges. */
    {"memory.delete", CAP_MEMORY_ADMIN, "delete a memory"},
    {"memory.supersede", CAP_MEMORY_WRITE, "supersede a memory"},
    /* update overwrites content with no prior value kept, so it is a write and
     * must not fall through to the memory.* read prefix below. */
    {"memory.update", CAP_MEMORY_WRITE, "update memory content"},
    {"memory.reject", CAP_MEMORY_WRITE, "reject a memory"},
    {"memory.restore", CAP_MEMORY_ADMIN, "restore a rejected memory"},
    {"memory.review_list", CAP_MEMORY_READ, "review visible memories"},
    {"memory.correction_proposals", CAP_MEMORY_READ, "inspect correction drafts"},
    {"memory.review_correction", CAP_MEMORY_WRITE, "review a correction draft"},
    {"memory.reembed_start", CAP_INDEX_ADMIN, "stage a memory embedding version"},
    {"memory.reembed_cutover", CAP_INDEX_ADMIN, "activate a memory embedding version"},
    {"memory.reembed_rollback", CAP_INDEX_ADMIN, "restore a memory embedding version"},
    {"memory.reembed_status", CAP_MEMORY_READ, "inspect memory embedding progress"},
    {"memory.repair", CAP_INDEX_ADMIN, "repair memory vectors"},
    {"memory.rebuild", CAP_INDEX_ADMIN, "rebuild memory vectors"},
    {"memory.reindex", CAP_INDEX_ADMIN, "rebuild memory metadata"},
    /* Typed-fact corrections sit at WRITE, not the ADMIN tier memory.delete was
     * just moved to, and for exactly the reason given there: writing and
     * destroying are different privileges. None of these destroys anything.
     * Retraction stamps superseded_at or sets the tombstone flag and the row is
     * RETAINED and auditable either way, and unmerge flips an audit flag. They
     * belong with the correcting write. */
    {"facts.retract", CAP_MEMORY_WRITE, "retract a typed fact"},
    {"entities.merge", CAP_MEMORY_WRITE, "merge two entities"},
    {"entities.unmerge", CAP_MEMORY_WRITE, "reverse an entity merge"},
    {"memory.user_capture", CAP_MEMORY_WRITE, "capture per-user memory"},
    {"learning.approaches", CAP_MEMORY_READ, "read scoped canonical approach observations"},
    {"learning.task_cost", CAP_MEMORY_READ, "report declared task costs without policy promotion"},
    {"action.receipt", CAP_TOOL_EXECUTE, "inspect and reconcile owned action receipts"},
    {"learning.application", CAP_MEMORY_WRITE, "record receipt-bound user procedure feedback"},
    {"memory.receipt_forget", CAP_MEMORY_WRITE, "remove owned encrypted receipt replay payloads"},
    {"memory.*", CAP_MEMORY_READ, "memory operation"},
    /* Index (prefix) */
    {"blast_radius.preview", CAP_INDEX_READ, "blast radius preview"},
    {"index.*", CAP_INDEX_READ, "index operation"},
    /* Rules (exact admin before read prefix) */
    {"rules.delete", CAP_RULES_ADMIN, "delete rule"},
    {"rules.*", CAP_RULES_READ, "rules operation"},
    {"skill.list", CAP_SESSION_READ, "skill list"},
    {"skill.show", CAP_SESSION_READ, "skill show"},
    {"skill.*", CAP_TOOL_WRITE, "skill mutation"},
    {"toolset.*", CAP_SESSION_READ, "toolset operation"},
    /* Collab rules (exact admin before read prefix) */
    {"collab_rules.approve", CAP_RULES_ADMIN, "approve collab rule"},
    {"collab_rules.reject", CAP_RULES_ADMIN, "reject collab rule"},
    {"collab_rules.retire", CAP_RULES_ADMIN, "retire collab rule"},
    {"collab_rules.*", CAP_RULES_READ, "collab rules operation"},
    /* Working memory (prefix) */
    {"wm.*", CAP_SESSION_READ, "working memory operation"},
    /* Per-session primary agent selection */
    {"primary.*", CAP_SESSION_READ, "primary agent selection"},
    {"work.*", CAP_TOOL_EXECUTE, "work queue operation"},
    {"attempt.*", CAP_SESSION_READ, "attempt log operation"},
    /* Dashboard (prefix) */
    {"dashboard.*", CAP_DASHBOARD_READ, "dashboard operation"},
    {"economizer.*", CAP_DASHBOARD_READ, "economizer telemetry"},
    {"audit.verify", CAP_DASHBOARD_READ, "WORM audit chain verify"},
    {"audit.captures", CAP_DASHBOARD_READ, "list audit-on-bus capture streams"},
    {"audit.activity", CAP_DASHBOARD_READ, "query unified operator audit activity feed"},
    {"audit.replay", CAP_DASHBOARD_READ, "replay an audit-on-bus capture stream"},
    {"audit.checkpoint", CAP_TOOL_EXECUTE, "WORM audit checkpoint"},
    {"audit.seal", CAP_TOOL_EXECUTE, "WORM audit seal snapshot"},
    {"audit.snapshot", CAP_TOOL_EXECUTE, "WORM audit metric snapshot"},
    {"hosts.list", CAP_DASHBOARD_READ, "host + GPU inventory"},
    {"embedders.list", CAP_DASHBOARD_READ, "selectable embedder inventory"},
    {"lsp.*", CAP_DASHBOARD_READ, "lsp status"},
    /* Workspace. Reads (context/get/list) are index:read; register/remove
     * mutate the instance-scoped registry and a detached client performs them
     * remotely, so they are tool:execute (a read-scoped bearer is denied) but
     * NOT local-UDS-only — see the /v1/workspaces rows. */
    {"workspace.context", CAP_INDEX_READ, "workspace context"},
    {"workspace.get", CAP_INDEX_READ, "workspace manifest"},
    {"workspace.list", CAP_INDEX_READ, "list workspaces"},
    {"workspace.add", CAP_TOOL_EXECUTE, "register a workspace"},
    {"workspace.remove", CAP_TOOL_EXECUTE, "remove a workspace"},
    {"workspace.mirror-sync", CAP_TOOL_EXECUTE, "sync client diff to a mirror workspace"},
    {"runner.poll", CAP_TOOL_EXECUTE, "detached workspace runner poll"},
    {"runner.respond", CAP_TOOL_EXECUTE, "detached workspace runner respond"},
    /* Compute */
    {"tool.execute", CAP_TOOL_EXECUTE, "execute tool"},
    {"delegate", CAP_DELEGATE, "delegate task"},
    {"delegate.aggregate", CAP_DELEGATE, "Mixture-of-Agents ensemble aggregate"},
    {"roundtable.review", CAP_DELEGATE, "Go roundtable review transport"},
    {"dev.sweep", CAP_DELEGATE, "deepening sweep (spawns proposer delegates; analysis-only)"},
    {"delegate.status", CAP_DELEGATE, "delegate status"},
    {"delegate.reservation.forget", CAP_DELEGATE, "release a delegate replay reservation"},
    {"delegate.cancel_unassigned", CAP_DELEGATE, "cancel an unassigned delegate job"},
    /* Credential vault (WP-C.1): UDS-only in practice — the service layer refuses
     * any non-ATTEST_UDS_PEERCRED principal — but gated here as CAP_DELEGATE so a
     * scoped/read-only TCP bearer cannot even reach the route. */
    {"vault.unlock", CAP_DELEGATE, "unlock the credential vault"},
    {"vault.rekey", CAP_DELEGATE, "re-key the credential vault (password change)"},
    {"vault.set", CAP_DELEGATE, "store a vault credential"},
    {"vault.set_server", CAP_DELEGATE, "store a server-principal vault credential"},
    {"vault.capability", CAP_DELEGATE, "manage the vault:write:server capability"},
    {"vault.list", CAP_DELEGATE, "list vault credential names"},
    {"vault.delete", CAP_DELEGATE, "delete a vault credential"},
    {"vault.lock", CAP_DELEGATE, "lock the credential vault"},
    {"cert.issue", CAP_DELEGATE, "issue an mTLS client cert"},
    {"cert.sign", CAP_DELEGATE, "sign a client-generated mTLS CSR"},
    {"cert.list", CAP_DELEGATE, "list issued mTLS client certs"},
    {"cert.revoke", CAP_DELEGATE, "revoke an mTLS client cert"},
    {"jobs.list", CAP_DELEGATE, "list delegate jobs"},
    {"jobs.status", CAP_DELEGATE, "delegate job status"},
    {"jobs.logs", CAP_DELEGATE, "delegate job logs"},
    {"jobs.cancel", CAP_DELEGATE, "cancel delegate job"},
    {"aux.config_show", CAP_SESSION_READ, "auxiliary model config"},
    {"config.show", CAP_SESSION_READ, "show configuration"},
    {"config.get", CAP_SESSION_READ, "read configuration value"},
    {"config.deploy_env", CAP_SESSION_READ, "emit compose env for the backend record"},
    {"config.set", CAP_SESSION_ADMIN, "set configuration value"},
    {"pipeline.status", CAP_SESSION_READ, "roundtable authoring pipeline status"},
    {"pipeline.list", CAP_SESSION_READ, "list roundtable authoring pipelines"},
    {"pipeline.*", CAP_DELEGATE, "roundtable authoring pipeline control"},
    {"aux.test", CAP_DELEGATE, "execute auxiliary model test"},
    {"delegate.reply", CAP_DELEGATE, "delegate reply"},
    {"delegate.log", CAP_DELEGATE, "delegation episode log"},
    {"delegate.backend_list", CAP_DELEGATE, "list delegate execution backends"},
    {"delegate.backend_exec", CAP_DELEGATE, "execute through a delegate backend"},
    {"delegate.sandbox_list", CAP_DELEGATE, "list delegate sandbox images"},
    {"delegate.sandbox_gc", CAP_DELEGATE, "prune delegate sandbox images"},
    {"episode.list", CAP_DELEGATE, "list delegation episodes"},
    {"model.episodes", CAP_DELEGATE, "agent episode history"},
    {"eval.*", CAP_DELEGATE, "eval harness"},
    {"chat.send_stream", CAP_CHAT, "chat stream"},
    {"model.generate", CAP_CHAT, "tool-free canonical completion"},
    {"chat.graceful_cancel", CAP_CHAT, "cancel an in-flight chat turn (owner-authz)"},
    {"chat.interrupt", CAP_CHAT, "stop an in-flight turn and queue a steer (owner-authz)"},
    /* Tool definitions are read-only session metadata. Keeping this behind
     * CAP_TOOL_EXECUTE makes an authenticated query-only/thin-client bearer
     * fail during the MCP startup handshake before it can call even read-only
     * tools. Tool execution remains independently gated at mcp.call. */
    {"mcp.tools_list", CAP_SESSION_READ, "MCP tool list"},
    {"mcp.tools_wait", CAP_SESSION_READ, "wait for the MCP tool list to change"},
    {"mcp.audit", CAP_TOOL_EXECUTE, "MCP OSV audit"},
    {"mcp.recheck", CAP_TOOL_EXECUTE, "MCP OSV recheck"},
    {"mcp.call", CAP_TOOL_EXECUTE, "MCP tool call"},
    {"help.get", CAP_SESSION_READ, "read the built-in help index"},
    /* Triggers */
    {"trigger.*", CAP_TOOL_EXECUTE, "trigger operation"},

    /* ── op-parity capability assignments (P2) ───────────────────────────────
     * Every dispatch method gets an explicit, intentional capability so the
     * /v1 route gate (which inherits caps from these via the op twin) and the
     * NDJSON gate both stop falling back to CAPS_ALL (deny-by-default = UDS-
     * only by accident). Reads get a *_READ cap so query/scoped bearers can
     * reach them; ordinary mutations get execute/admin (in CAPS_AUTHENTICATED,
     * so an authenticated remote bearer may invoke them). Full corpus/index
     * REBUILDS use CAP_INDEX_ADMIN, which is deliberately outside
     * CAPS_AUTHENTICATED — i.e. UDS / local-trust only. */
    /* Knowledge base: search/status read; build/ingest/update rebuild the store. */
    {"kb.search", CAP_INDEX_READ, "knowledge search"},
    {"evidence.trace_retrieval_event", CAP_INDEX_READ, "audit retrieval-evidence trace"},
    {"evidence.provenance_retrieval_event", CAP_INDEX_READ, "audit source provenance"},
    {"evidence.fidelity_retrieval_event", CAP_INDEX_READ, "audit answer fidelity"},
    {"kb.status", CAP_DASHBOARD_READ, "knowledge base status"},
    {"optimize.export", CAP_DASHBOARD_READ, "bandit optimization export"},
    {"optimize.promote", CAP_INDEX_ADMIN, "promote a bandit arm to default"},
    {"optimize.replay_record", CAP_INDEX_ADMIN, "record bandit replay attribution"},
    {"calibration.readiness", CAP_DASHBOARD_READ, "calibration readiness report"},
    {"demotion.check", CAP_DASHBOARD_READ, "demotion dry-run report"},
    {"ranker.export_view", CAP_DASHBOARD_READ, "ranker training-view export"},
    {"ranker.fit", CAP_TOOL_EXECUTE, "fit + benchmark-gate the ranker model"},
    {"kb.build", CAP_INDEX_ADMIN, "build knowledge base"},
    {"kb.ingest", CAP_INDEX_ADMIN, "ingest corpus"},
    {"kb.update", CAP_INDEX_ADMIN, "update knowledge base"},
    {"kb.docs.push", CAP_INDEX_ADMIN, "push documents into the knowledge base (ingest)"},
    {"kb.pipeline.status", CAP_INDEX_READ, "corpus processing pipeline status (read)"},
    {"kb.pipeline.drain", CAP_INDEX_ADMIN, "drain corpus processing pipeline stages"},
    {"kb.ingest.status", CAP_INDEX_READ, "knowledge-base ingest status (read)"},
    {"kb.reembed", CAP_INDEX_ADMIN, "reset and re-embed the vector store (dim change)"},
    {"memory.embed", CAP_INDEX_ADMIN, "(re)generate memory embeddings"},
    /* Code index/graph rebuilds (mutating) — distinct from the index.* reads. */
    {"index.scan", CAP_INDEX_ADMIN, "scan / re-index the codebase"},
    {"graph.sync_code", CAP_INDEX_ADMIN, "sync the code graph"},
    {"graph.*", CAP_INDEX_READ, "code graph query"},
    /* Curator: queries read; synthesize rebuilds artifacts (LLM). */
    {"curator.synthesize", CAP_INDEX_ADMIN, "curator synthesis"},
    {"curator.*", CAP_INDEX_READ, "curator query"},
    /* Cron: list/show/history read; mutations schedule or trigger jobs. */
    {"cron.list", CAP_SESSION_READ, "list cron jobs"},
    {"cron.show", CAP_SESSION_READ, "show cron job"},
    {"cron.history", CAP_SESSION_READ, "cron job history"},
    {"cron.*", CAP_TOOL_EXECUTE, "cron job mutation"},
    /* Providers / models: catalogs read; configuration mutations are admin. */
    {"provider.connection_models", CAP_SESSION_READ, "list connection models"},
    {"provider.connections", CAP_SESSION_READ, "list configured providers"},
    {"provider.list", CAP_SESSION_READ, "list providers"},
    {"provider.get", CAP_SESSION_READ, "get provider"},
    {"provider.show", CAP_SESSION_READ, "show provider"},
    {"provider.models", CAP_SESSION_READ, "provider models"},
    {"provider.quota", CAP_SESSION_READ, "provider quota"},
    {"provider.*", CAP_SESSION_ADMIN, "provider configuration"},
    {"catalog.list", CAP_SESSION_READ, "list catalogued models"},
    {"catalog.show", CAP_SESSION_READ, "show a catalogued model"},
    {"catalog.refresh", CAP_SESSION_ADMIN, "refresh model catalog"},
    /* Identity: show/diff read; snapshot mutates. */
    {"identity.snapshot", CAP_SESSION_ADMIN, "snapshot identity"},
    {"identity.*", CAP_SESSION_READ, "identity query"},
    /* Dogfood: report is a read view; review/tag write feedback. */
    {"dogfood.report", CAP_DASHBOARD_READ, "dogfood report"},
    {"dogfood.*", CAP_TOOL_EXECUTE, "dogfood feedback"},
    /* Insights overview (read). */
    {"insights.overview", CAP_DASHBOARD_READ, "insights overview"},
    /* Server worker-pool status (read). */
    {"workers", CAP_DASHBOARD_READ, "server worker-pool status"},
    /* Delegate launch + the singular job.* alias of jobs.*. */
    {"delegate.launch", CAP_DELEGATE, "launch delegate"},
    {"job.*", CAP_DELEGATE, "delegate job operation"},
    /* Rules generation creates rules via LLM (admin), unlike the rules.* reads. */
    {"rules.generate", CAP_RULES_ADMIN, "generate collab rules"},
    /* Work board is a read view (the work.* default is tool:execute). */
    /* Delegate worktree maintenance. */
    {"worktree.gc", CAP_TOOL_EXECUTE, "garbage-collect delegate worktrees"},
    /* Sentinel */
    {NULL, 0, NULL}};

const int method_registry_count =
    (int)(sizeof(method_registry) / sizeof(method_registry[0])) - 1; /* exclude sentinel */

/* --- Capability check --- */

uint32_t server_capability_for_method(const char *method)
{
   /* Same exact-then-prefix lookup as server_policy_for_method; derive the
    * cap from the matched entry, or deny-by-default for an unknown method. */
   const method_policy_t *policy = server_policy_for_method(method);
   return policy ? policy->required_caps : CAPS_ALL;
}

/* Return the policy entry for a method, or NULL if not registered */
const method_policy_t *server_policy_for_method(const char *method)
{
   /* Pass 1: exact matches */
   for (int i = 0; i < method_registry_count; i++)
   {
      const char *pat = method_registry[i].method;
      size_t plen = strlen(pat);
      if (plen > 0 && pat[plen - 1] == '*')
         continue;
      if (strcmp(method, pat) == 0)
         return &method_registry[i];
   }

   /* Pass 2: prefix matches */
   for (int i = 0; i < method_registry_count; i++)
   {
      const char *pat = method_registry[i].method;
      size_t plen = strlen(pat);
      if (plen > 0 && pat[plen - 1] == '*')
      {
         if (strncmp(method, pat, plen - 1) == 0)
            return &method_registry[i];
      }
   }

   return NULL;
}

/* --- Auth handler --- */

int server_ct_equal(const char *a, const char *b)
{
   return aimee_core_credential_equal(a, b);
}

/* server_session.c: server-side session management handlers */
#include "platform_process.h"

/* Generate a UUID using platform random */
static int generate_uuid(char *buf, size_t len)
{
   unsigned char raw[16];
   if (platform_random_bytes(raw, sizeof(raw)) != 0)
   {
      if (buf && len)
         buf[0] = '\0';
      return -1;
   }
   snprintf(buf, len, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
            raw[0], raw[1], raw[2], raw[3], raw[4], raw[5], raw[6], raw[7], raw[8], raw[9], raw[10],
            raw[11], raw[12], raw[13], raw[14], raw[15]);
   return 0;
}

/* Use the account the ingress authenticated. Root web backends and certificate
 * clients share process UIDs, which are not their session ownership identity. */
static const char *session_caller_principal(const server_conn_t *conn, char fallback[32])
{
   if (conn->attested_transport > ATTEST_NONE && conn->attested_transport <= ATTEST_MTLS_CLIENT &&
       conn->vault_principal[0])
      return conn->vault_principal;
   snprintf(fallback, 32, "uid:%d", (int)conn->peer_uid);
   return fallback;
}

int handle_session_create(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   cJSON *jct = cJSON_GetObjectItemCaseSensitive(req, "client_type");
   const char *client_type = cJSON_IsString(jct) ? jct->valuestring : "cli";

   (void)ctx;

   /* Generate session ID (persisted in DB, not RAM) */
   char sid[64];
   if (generate_uuid(sid, sizeof(sid)) != 0)
      return server_send_error(conn, "secure entropy unavailable; session not created", NULL);

   char fallback[32];
   const char *principal = session_caller_principal(conn, fallback);

   char ts[32];
   now_utc(ts, sizeof(ts));

   if (db1_server_session_create(sid, client_type, principal) != 0)
      return server_send_error(conn, "failed to create session", NULL);

   cJSON *resp = jo_ok();
   cJSON_AddStringToObject(resp, "session_id", sid);
   cJSON_AddStringToObject(resp, "created_at", ts);
   return server_send_ok(conn, resp);
}

/* External SDK archive only. This scope never replaces host primary history or
 * introduces execution/proof/control events. Repeated equal snapshots reuse an
 * exact content-bound checkpoint; old compatibility transcripts are not merged. */
int handle_session_record_transcript(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   (void)ctx;
   cJSON *jsid = cJSON_GetObjectItemCaseSensitive(req, "session_id");
   const char *sid = cJSON_IsString(jsid) ? jsid->valuestring : NULL;
   if (!sid || !sid[0])
      return server_send_error(conn, "session_id required", NULL);
   /* Enforce the same id invariant as handle_hooks_session_start: this route
    * makes durable canonical session writes keyed by sid, so it
    * must not admit ids the other session entry points would reject. */
   if (!is_safe_id(sid))
      return server_send_error(conn, "invalid session_id (must be alphanumeric/dash/underscore)",
                               NULL);

   cJSON *jmsgs = cJSON_GetObjectItemCaseSensitive(req, "messages");
   if (!cJSON_IsArray(jmsgs) || !aimee_ir_json_unique(req))
      return server_send_error(conn, "unique transcript array required", NULL);

   const char *client_type = "claude-code";
   const cJSON *jct = cJSON_GetObjectItemCaseSensitive(req, "client_type");
   const cJSON *provider = cJSON_GetObjectItemCaseSensitive(req, "provider");
   if ((jct && (!cJSON_IsString(jct) || strcmp(jct->valuestring, client_type))) ||
       (provider && (!cJSON_IsString(provider) || strcmp(provider->valuestring, client_type))))
      return server_send_error(conn, "unsupported external transcript source", NULL);
   char fallback[32];
   const char *caller = session_caller_principal(conn, fallback);

   /* Check an existing owner before parsing/hashing content. A missing row is
    * not registered until the upload is valid and this lane is supported. */
   db1_server_session_owner_t existing;
   int missing_session = db1_server_session_owner_get(sid, &existing) != 0;
   if (!missing_session && strcmp(existing.principal, caller) != 0)
      return server_send_error(conn, "session_id owned by another principal", NULL);

   /* Authenticated upload ownership is not proof of original authorship of
    * each imported role:user segment. No adapter for safe-source-v2 exists. */
   if (host_text_required())
      return server_send_error(conn, "original transcript provenance unsupported", NULL);
   cJSON *observations = aimee_frontend_claude_transcript_import(jmsgs, sid);
   if (!observations)
      return server_send_error(conn, "unsupported or invalid external transcript", NULL);
   char *messages_json = cJSON_PrintUnformatted(observations);
   cJSON_Delete(observations);
   if (!messages_json)
      return server_send_error(conn, "failed to serialize canonical observations", NULL);
   /* Include the exact parsed source (including SDK IDs/bookkeeping), fixed
    * import scope and session. Equal display text is not equal source custody. */
   cJSON *source = cJSON_CreateObject();
   char *source_json = NULL;
   if (source && cJSON_AddStringToObject(source, "scope", "external-sdk:claude-code") &&
       cJSON_AddStringToObject(source, "session_id", sid) &&
       cJSON_AddItemReferenceToObject(source, "records", jmsgs))
      source_json = cJSON_PrintUnformatted(source);
   cJSON_Delete(source);
   char checkpoint[65];
   int bound = source_json && !aimee_sha256_hex(source_json, strlen(source_json), checkpoint);
   free(source_json);
   if (!bound)
   {
      free(messages_json);
      return server_send_error(conn, "failed to bind external transcript", NULL);
   }

   /* Register (idempotent) so the session is locatable even if SessionStart never
    * ran, then enforce ownership on the FINAL row before any durable write. When
    * the row is missing we create it and always re-read: success requires a row to
    * actually be present afterwards (not merely a create that returned ok), which
    * also covers a create that raced a concurrent create. Whether the row
    * pre-existed, we just created it, or it appeared via a race, it must belong to
    * the caller — otherwise a caller could overwrite another principal's transcript
    * under a known session id. */
   db1_server_session_owner_t final_owner;
   if (db1_server_session_owner_get(sid, &final_owner) != 0)
   {
      (void)db1_server_session_create(sid, client_type, caller);
      if (db1_server_session_owner_get(sid, &final_owner) != 0)
      {
         free(messages_json);
         return server_send_error(conn, "failed to register session", NULL);
      }
   }
   if (strcmp(final_owner.principal, caller) != 0)
   {
      free(messages_json);
      return server_send_error(conn, "session_id owned by another principal", NULL);
   }

   int rc = db1_session_ir_history_save(sid, checkpoint, "external-sdk:claude-code", caller,
                                        messages_json);
   free(messages_json);
   if (rc != 0)
      return server_send_error(conn, "failed to persist canonical external observations", NULL);

   cJSON *resp = jo_ok();
   cJSON_AddStringToObject(resp, "session_id", sid);
   cJSON_AddStringToObject(resp, "view", "external_sdk");
   cJSON_AddStringToObject(resp, "snapshot_digest", checkpoint);
   return server_send_ok(conn, resp);
}

int handle_session_list(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   (void)ctx;

   cJSON *jlimit = cJSON_GetObjectItemCaseSensitive(req, "limit");
   int limit = cJSON_IsNumber(jlimit) ? (int)jlimit->valuedouble : 100;
   if (limit < 1)
      limit = 100;
   if (limit > 100)
      limit = 100;

   db1_server_session_record_t rows[100];
   int n = db1_server_session_record_list_recent(rows, limit);
   if (n < 0)
      return server_send_error(conn, "failed to list sessions", NULL);

   cJSON *sessions = cJSON_CreateArray();
   for (int i = 0; i < n; i++)
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "id", rows[i].id);
      cJSON_AddStringToObject(s, "client_type", rows[i].client_type);
      cJSON_AddStringToObject(s, "principal", rows[i].principal);
      cJSON_AddStringToObject(s, "title", rows[i].title);
      cJSON_AddStringToObject(s, "created_at", rows[i].created_at);
      cJSON_AddStringToObject(s, "last_activity_at", rows[i].last_activity_at);
      cJSON_AddStringToObject(s, "outcome", rows[i].outcome);
      if (rows[i].claude_session_id[0])
         cJSON_AddStringToObject(s, "claude_session_id", rows[i].claude_session_id);
      cJSON_AddItemToArray(sessions, s);
      db1_server_session_record_free(&rows[i]);
   }

   cJSON *resp = jo_ok();
   cJSON_AddItemToObject(resp, "sessions", sessions);
   return server_send_ok(conn, resp);
}

int handle_session_get(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   (void)ctx;

   cJSON *jsid = cJSON_GetObjectItemCaseSensitive(req, "session_id");
   const char *sid = cJSON_IsString(jsid) ? jsid->valuestring : NULL;
   if (!sid || !sid[0])
      return server_send_error_kind(conn, SERVER_ERR_INVALID_ARGUMENT, "missing session_id", NULL);

   db1_server_session_record_t row;
   if (db1_server_session_record_get(sid, &row) != 0)
      return server_send_error_kind(conn, SERVER_ERR_NOT_FOUND, "session not found", NULL);

   cJSON *resp = jo_ok();
   cJSON *s = cJSON_CreateObject();
   cJSON_AddStringToObject(s, "id", row.id);
   cJSON_AddStringToObject(s, "client_type", row.client_type);
   cJSON_AddStringToObject(s, "principal", row.principal);
   cJSON_AddStringToObject(s, "title", row.title);
   cJSON_AddStringToObject(s, "created_at", row.created_at);
   cJSON_AddStringToObject(s, "last_activity_at", row.last_activity_at);
   cJSON_AddStringToObject(s, "outcome", row.outcome);
   if (row.claude_session_id[0])
      cJSON_AddStringToObject(s, "claude_session_id", row.claude_session_id);
   cJSON_AddItemToObject(resp, "session", s);
   db1_server_session_record_free(&row);

   return server_send_ok(conn, resp);
}

/* --- Authenticated identity: who, not what-may-they-do. See server.h. --- */

int server_account_is_person(const char *account)
{
   /* No re-verification here, deliberately. The channel, the session and the
    * account were each verified once at message receipt; a request that failed
    * any of them never reached a handler. This reads the result ingress already
    * carried on the request -- checking it again at every surface would cost
    * work to re-learn something already proven. */
   return account && account[0] ? 1 : 0;
}

memory_authority_t server_account_memory_authority(const char *account)
{
   const request_context_t *owner = request_context_get();
   return server_account_is_person(account) && !(owner && owner->model_execution)
              ? MEMORY_AUTHORITY_USER
              : MEMORY_AUTHORITY_MODEL;
}

const char *server_request_account(void)
{
   const char *account = request_context_caller_subject();
   return account ? account : "";
}
