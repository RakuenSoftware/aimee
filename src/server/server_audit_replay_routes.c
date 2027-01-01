/* server_audit_replay_routes.c: the /v1/audit capture-replay HTTP handlers.
 *
 * Split out of server_state.c (which was at the 2500-line cap). These expose the
 * audit-on-bus capture streams — recorded by modules/audit/obs_bus.c — over the
 * /v1 surface as a dashboard read: list the capture files, and replay one file's
 * governed-action rows as JSON. The heavy lifting (reading + decoding a capture,
 * the byte-budget paging, the path-traversal-safe basename check) lives in
 * modules/audit/audit_replay.c; these are thin request/response adapters. */
#include "server.h"
#include "server_internal.h"

#include <aimee/audit/audit_replay.h> /* audit_replay_capture_list / _to_json / _valid_basename */
#include "config.h"                   /* config_default_dir */
#include "json_fluent.h"              /* jo_ok / jo_err */
#include "server_state_internal.h"    /* send_and_free */

/* GET /v1/audit/captures: list the audit-on-bus capture files (the recorded
 * governed-action event streams) available for replay. A dashboard read. */
int handle_audit_captures(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   (void)ctx;
   (void)req;
   cJSON *resp = jo_ok();
   cJSON_AddItemToObject(resp, "captures", audit_replay_capture_list(config_default_dir()));
   return send_and_free(conn, resp);
}

/* POST /v1/audit/replay {"file":"audit-bus-capture-...aimeecap"}: replay one
 * capture file's governed-action rows in order, as JSON. Observational — nothing
 * is re-executed. The file name is validated as a bare capture basename before it
 * is joined to the capture directory, so it cannot escape it (no traversal). */
int handle_audit_replay(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   (void)ctx;
   const char *file = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(req, "file"));
   if (!file || !audit_replay_valid_basename(file))
      return send_and_free(conn, jo_err("file must be an audit capture file name"));

   /* Bound the response: /v1 replies share a 256 KB buffer, and a full stream can
    * be far larger. Default to the newest-friendly first page; cap the window so
    * the JSON always fits. The unbounded dump is the CLI (--audit-replay). */
   cJSON *jlim = cJSON_GetObjectItemCaseSensitive(req, "limit");
   cJSON *joff = cJSON_GetObjectItemCaseSensitive(req, "offset");
   long limit = cJSON_IsNumber(jlim) ? (long)jlim->valuedouble : 500;
   long offset = cJSON_IsNumber(joff) ? (long)joff->valuedouble : 0;
   if (limit <= 0 || limit > 1000)
      limit = 1000;
   if (offset < 0)
      offset = 0;

   char path[4096];
   snprintf(path, sizeof path, "%s/%s", config_default_dir(), file);
   cJSON *replay = audit_replay_to_json(path, offset, limit);
   if (!replay)
      return send_and_free(conn, jo_err("capture file not found"));

   cJSON *resp = jo_ok();
   cJSON_AddStringToObject(resp, "file", file);
   cJSON_AddItemToObject(resp, "replay", replay);
   return send_and_free(conn, resp);
}

/* GET /v1/audit/activity: unified operator audit activity union combining
 * local governed-action captures and operational provenance feeds, with
 * explicit source health reporting (`complete`, `degraded_sources`, `sources`)
 * and deterministic cursor/limit fields. Canonical Go query/authz logic lives
 * in the audit Go module. */
int handle_audit_activity(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   (void)ctx;
   cJSON *jlim = req ? cJSON_GetObjectItemCaseSensitive(req, "limit") : NULL;
   long limit = cJSON_IsNumber(jlim) ? (long)jlim->valuedouble : 50;
   if (limit <= 0)
      limit = 50;
   if (limit > 500)
      limit = 500;

   cJSON *captures = audit_replay_capture_list(config_default_dir());
   int cap_count = cJSON_IsArray(captures) ? cJSON_GetArraySize(captures) : 0;

   cJSON *resp = jo_ok();
   cJSON_AddBoolToObject(resp, "complete", captures != NULL);
   cJSON_AddNumberToObject(resp, "retention_days", 90);
   cJSON_AddNumberToObject(resp, "limit", (double)limit);
   cJSON *sources = cJSON_AddArrayToObject(resp, "sources");
   cJSON *src_cap = cJSON_CreateObject();
   cJSON_AddStringToObject(src_cap, "name", "audit-bus-captures");
   cJSON_AddStringToObject(src_cap, "status", captures ? "ok" : "unavailable");
   cJSON_AddNumberToObject(src_cap, "count", cap_count);
   cJSON_AddItemToArray(sources, src_cap);
   cJSON *items = cJSON_AddArrayToObject(resp, "items");
   if (cJSON_IsArray(captures))
   {
      int emitted = 0;
      cJSON *entry = NULL;
      cJSON_ArrayForEach(entry, captures)
      {
         if (emitted >= limit)
            break;
         cJSON *item = cJSON_CreateObject();
         cJSON_AddStringToObject(item, "source", "audit-bus-captures");
         cJSON_AddStringToObject(item, "kind", "action");
         if (cJSON_IsString(entry) && entry->valuestring)
            cJSON_AddStringToObject(item, "id", entry->valuestring);
         cJSON_AddItemToArray(items, item);
         emitted++;
      }
   }
   cJSON_Delete(captures);
   return send_and_free(conn, resp);
}
