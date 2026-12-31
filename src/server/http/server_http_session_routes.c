/* server_http_session_routes.c: per-session persona/primary/presence routes
 * and shared authorization / API-status helpers.
 *
 * Split out of server_http.c along the same seam as server_http_config_routes.c
 * and server_http_routes_git.c.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "server_http_internal.h"
#include "server_http.h"
#include "server.h"
#include <aimee/core/connection/auth.h>
#include <aimee/delegates/delegate_role.h>
#include "server_http_authz.h"
#include "server_http_identity.h"
#include "db1_client/server_sessions.h"
#include "server/browser_session_owner.h"
#include "agent_config.h"
#include "persona.h"
#include "presence.h"
#include "request_context.h"
#include "config.h"
#include "util.h"
#include "cJSON.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ── per-session persona store ──────────────────────────────────────────── */

#define SHTTP_MAX_SESSIONS 256

static struct
{
   char session_id[128];
   char persona[PERSONA_NAME_MAX];
} g_sessions[SHTTP_MAX_SESSIONS];
static int g_session_count = 0;
static pthread_mutex_t g_session_lock = PTHREAD_MUTEX_INITIALIZER;

void session_persona_set(const char *session_id, const char *persona)
{
   if (!session_id || !session_id[0] || !persona || !persona[0])
      return;
   pthread_mutex_lock(&g_session_lock);
   for (int i = 0; i < g_session_count; i++)
   {
      if (strcmp(g_sessions[i].session_id, session_id) == 0)
      {
         snprintf(g_sessions[i].persona, sizeof(g_sessions[i].persona), "%s", persona);
         pthread_mutex_unlock(&g_session_lock);
         return;
      }
   }
   int slot = (g_session_count < SHTTP_MAX_SESSIONS)
                  ? g_session_count++
                  : (SHTTP_MAX_SESSIONS - 1); /* overwrite last */
   snprintf(g_sessions[slot].session_id, sizeof(g_sessions[slot].session_id), "%s", session_id);
   snprintf(g_sessions[slot].persona, sizeof(g_sessions[slot].persona), "%s", persona);
   pthread_mutex_unlock(&g_session_lock);
}

int session_persona_get(const char *session_id, char *out, size_t n)
{
   if (out && n)
      out[0] = '\0';
   if (!session_id || !session_id[0] || !out || !n)
      return 0;
   int found = 0;
   pthread_mutex_lock(&g_session_lock);
   for (int i = 0; i < g_session_count; i++)
   {
      if (strcmp(g_sessions[i].session_id, session_id) == 0)
      {
         snprintf(out, n, "%s", g_sessions[i].persona);
         found = 1;
         break;
      }
   }
   pthread_mutex_unlock(&g_session_lock);
   return found;
}

/* Selection belongs to the durable, authenticated session, not the connection cache. */
static const char *session_primary_actor(void)
{
   const request_context_t *owner = request_context_get();
   return owner && owner->vault_principal[0] ? owner->vault_principal : NULL;
}

int session_primary_set(const char *session_id, const char *agent)
{
   const char *actor = session_primary_actor();
   if (!actor || !session_id || !session_id[0] || !agent || !agent[0] ||
       strlen(agent) >= MAX_AGENT_NAME)
      return -1;
   return db1_server_session_primary_set(actor, session_id, agent);
}

int session_primary_get(const char *session_id, char *out, size_t n)
{
   if (out && n)
      out[0] = 0;
   const char *actor = session_primary_actor();
   if (!actor || !session_id || !session_id[0] || !out || !n ||
       db1_server_session_primary_get(actor, session_id, out, n) != 0)
      return -1;
   return out[0] ? 1 : 0;
}

int session_primary_clear(const char *session_id)
{
   const char *actor = session_primary_actor();
   if (!actor || !session_id || !session_id[0])
      return -1;
   return db1_server_session_primary_set(actor, session_id, "");
}

const char *server_http_delegate_block(const char *session_id, const char *role, const char *prompt,
                                       char *buf, size_t n)
{
   if (!buf || !n)
      return NULL;
   size_t plen = prompt ? strlen(prompt) : 0;
   if (plen == 0)
   {
      snprintf(buf, n, "missing prompt");
      return buf;
   }
   if (plen < 20)
   {
      snprintf(buf, n, "prompt too short (%zu chars)", plen);
      return buf;
   }
   if (!role || !role[0])
      return NULL;
   char pname[PERSONA_NAME_MAX] = "";
   if (!(session_id && session_id[0] && session_persona_get(session_id, pname, sizeof(pname))))
      config_current_persona(pname, sizeof(pname));
   persona_t p;
   persona_load(NULL, pname, &p);
   const char *out = NULL;
   if (!persona_delegates_enabled(&p))
   {
      snprintf(buf, n, "the '%s' persona does not use delegates; do the work yourself", p.name);
      out = buf;
   }
   else if (delegate_role_is_write(role) && !persona_delegates_writes(&p))
   {
      snprintf(buf, n, "the '%s' persona uses read-only delegates only; '%s' is a write role",
               p.name, role);
      out = buf;
   }
   persona_free(&p);
   return out;
}

/* ── auth ───────────────────────────────────────────────────────────────── */

int server_http_authorize(int is_tcp, const char *bearer_cfg, const char *auth_header,
                          const char *api_key_header, int has_session_key)
{
   int have_bearer = bearer_cfg && bearer_cfg[0];
   int authorized = 0;

   /* Session-scoping is refused unless a bearer is configured — prevents an
    * unauthenticated session-scoping pivot, on any transport. */
   if (has_session_key && !have_bearer)
      return 503;

   if (!is_tcp)
      return 0; /* UDS: filesystem-permission auth, no token */

   /* TCP requires a configured bearer and a matching Authorization header. */
   if (!have_bearer)
      return 503;
   authorized = server_http_bearer_matches(aimee_core_bearer_token(auth_header), bearer_cfg);
   authorized |= server_http_bearer_matches(api_key_header, bearer_cfg);
   if (!authorized)
      return 401;
   return 0;
}

/* The declarative /v1 route registry (server_http_routes.inc, included below)
 * is the single source of truth for dispatch, per-route capabilities, and the
 * OpenAPI path inventory. server_http_route_caps and server_http_route are thin
 * public entry points over it; route matching lives in route_match(). */

void server_http_api_status_report(int http_port, int bearer_configured, int rate_limit_per_min,
                                   char *buf, size_t n)
{
   if (!buf || n == 0)
      return;
   size_t off = 0;
#define SAR_APPEND(...)                                                                            \
   do                                                                                              \
   {                                                                                               \
      if (off < n)                                                                                 \
         off += (size_t)snprintf(buf + off, n - off, __VA_ARGS__);                                 \
   } while (0)

   SAR_APPEND("aimee /v1 HTTP API\n");
   if (http_port <= 0)
   {
      SAR_APPEND("  listener:      disabled (aimee.api.http_port unset)\n\n");
      SAR_APPEND("To use aimee as a model in VS Code (Continue/Cline/Roo/Copilot BYOK),\n"
                 "run `aimee api enable`. The trusted local socket generates and seals the\n"
                 "bearer directly into Vault; no credential is written to aimee.yaml.\n"
                 "Then re-run `aimee api status` for ready-to-paste provider snippets.\n");
      buf[n - 1] = '\0';
      return;
   }

   SAR_APPEND("  listener:      enabled on server loopback at http://127.0.0.1:%d/v1\n", http_port);
   SAR_APPEND("  bearer token:  %s\n", bearer_configured
                                           ? "configured"
                                           : "NOT configured — run `aimee api enable` locally "
                                             "(the listener refuses to bind without it)");
   if (rate_limit_per_min > 0)
      SAR_APPEND("  rate limit:    %d req/min\n", rate_limit_per_min);
   else
      SAR_APPEND("  rate limit:    unlimited\n");

   /* Per-user write authorization (0.3.0). The counter is surfaced here because
    * a counter nobody can read is not a metric — an operator mid-cutover needs
    * to see how much traffic the retired global is no longer letting through.
    *
    * Whether AIMEE_SERVER_TEAM_ID is configured is deliberately NOT reported
    * here: that check lives in the db1-backed resolver, and reaching for it
    * would drag storage into a status summary. The server already logs an ERROR
    * naming the variable at startup, which is where an operator diagnosing
    * "reads work but every write is denied" will actually be looking. */
   unsigned long long ignored = (unsigned long long)server_http_global_ignored_count();
   int retired_setting = server_http_remote_writes();
   if (ignored || retired_setting != SERVER_REMOTE_WRITES_OFF)
      SAR_APPEND("  remote_writes: aimee.api.remote_writes NO LONGER AUTHORIZES; %llu request(s) "
                 "refused that it would formerly have allowed "
                 "(remote_writes.global_ignored)\n",
                 ignored);

   SAR_APPEND("\nVS Code model-provider setup (base URL + bearer key + model `aimee`):\n");
   SAR_APPEND(
       "  Continue / Cline / Roo Code:                 http://127.0.0.1:%d/v1   model aimee\n",
       http_port);
   SAR_APPEND(
       "  Copilot \"Manage Models\" (OpenAI-compatible): http://127.0.0.1:%d/v1   model aimee\n",
       http_port);
   SAR_APPEND("\nThe URLs above are reachable only on the server host. From another machine, "
              "tunnel the port first:\n"
              "  ssh -L %d:127.0.0.1:%d <server-host>\n"
              "Then keep using http://127.0.0.1:%d/v1 on the client.\n",
              http_port, http_port, http_port);
   SAR_APPEND("\nUse a project:-scoped bearer (scope:project:<id>:<secret>) so the editor can\n"
              "read and chat but cannot perform admin mutations.\n");
   buf[n - 1] = '\0';
#undef SAR_APPEND
}

/* Persona + role-template /v1 route handlers (kept in a sibling .inc for size). */

/* The session's active persona (set via POST below), falling back to the durable
 * default when the session has none — so a reconnecting client (e.g. webchat)
 * can render the current selection. */
int route_session_persona_get(const char *session_id, char *resp, int cap)
{
   if (!session_id || !session_id[0])
      return err_json(resp, cap, 400, "missing session id");
   char name[PERSONA_NAME_MAX];
   if (!session_persona_get(session_id, name, sizeof(name)))
      snprintf(name, sizeof(name), "%s", aimee_mode_to_string(config_current_mode()));
   persona_t p;
   persona_load(NULL, name, &p);
   int rc = emit(resp, cap, persona_to_json(&p));
   persona_free(&p);
   return rc;
}

int route_session_persona_set(const char *session_id, const char *body, char *resp, int cap)
{
   if (!session_id || !session_id[0])
      return err_json(resp, cap, 400, "missing session id");
   cJSON *req = body ? cJSON_Parse(body) : NULL;
   cJSON *jn = req ? cJSON_GetObjectItemCaseSensitive(req, "name") : NULL;
   if (!cJSON_IsString(jn) || !jn->valuestring[0])
   {
      cJSON_Delete(req);
      return err_json(resp, cap, 400, "missing persona name");
   }
   char name[PERSONA_NAME_MAX];
   snprintf(name, sizeof(name), "%s", jn->valuestring);
   cJSON_Delete(req);

   if (!persona_is_builtin(name))
   {
      char path[PERSONA_PATH_MAX];
      if (persona_path(NULL, name, path, sizeof(path)) != 0)
         return err_json(resp, cap, 404, "no such persona");
   }
   session_persona_set(session_id, name);

   persona_t p;
   persona_load(NULL, name, &p);
   int rc = emit(resp, cap, persona_to_json(&p));
   persona_free(&p);
   return rc;
}

int route_session_primary_get(const char *session_id, char *resp, int cap)
{
   if (!session_id || !session_id[0])
      return err_json(resp, cap, 400, "missing session id");
   char name[MAX_AGENT_NAME] = "";
   if (session_primary_get(session_id, name, sizeof(name)) < 0)
      return err_json(resp, cap, 503, "session primary selection unavailable");
   cJSON *o = cJSON_CreateObject();
   cJSON_AddStringToObject(o, "agent", name);
   return emit(resp, cap, o);
}

int route_session_primary_set(const char *session_id, const char *body, char *resp, int cap)
{
   if (!session_id || !session_id[0])
      return err_json(resp, cap, 400, "missing session id");
   cJSON *req = body ? cJSON_Parse(body) : NULL;
   cJSON *jn = req ? cJSON_GetObjectItemCaseSensitive(req, "agent") : NULL;
   if (!cJSON_IsString(jn) || !jn->valuestring[0])
   {
      cJSON_Delete(req);
      return err_json(resp, cap, 400, "missing agent name");
   }
   if (strlen(jn->valuestring) >= MAX_AGENT_NAME)
   {
      cJSON_Delete(req);
      return err_json(resp, cap, 400, "agent name too long");
   }
   char name[MAX_AGENT_NAME];
   snprintf(name, sizeof(name), "%s", jn->valuestring);
   cJSON_Delete(req);

   /* Validate the agent exists in the pool before pinning it. */
   agent_t agbuf;
   if (agent_registry_find(name, &agbuf) != 0)
      return err_json(resp, cap, 404, "no such agent");

   if (session_primary_set(session_id, name) != 0)
      return err_json(resp, cap, 503, "session primary selection unavailable");
   cJSON *o = cJSON_CreateObject();
   cJSON_AddStringToObject(o, "agent", name);
   return emit(resp, cap, o);
}

int route_session_primary_clear(const char *session_id, char *resp, int cap)
{
   if (!session_id || !session_id[0])
      return err_json(resp, cap, 400, "missing session id");
   if (session_primary_clear(session_id) != 0)
      return err_json(resp, cap, 503, "session primary selection unavailable");
   cJSON *o = cJSON_CreateObject();
   cJSON_AddStringToObject(o, "agent", "");
   return emit(resp, cap, o);
}

/* ── unified-presence routes ────────────────────────────────────────────────
 * GET  /v1/sessions                  → list the owner's live presences
 * POST /v1/sessions/{id}/attach      → attach a surface (creates on first attach)
 * POST /v1/sessions/{id}/detach      → detach a surface
 * GET  /v1/sessions/{id}/events      → SSE presence-event stream (handled on the
 *                                      streaming path in handle_conn, not here)
 * See docs/proposals/accepted/aimee-unified-presence.md and presence.h. In the
 * local-first default the owner is the single local principal, so listing is
 * unscoped; multi-owner scoping is a distributed-mode-auth concern. */

int route_sessions_list(char *resp, int cap)
{
   /* presence_list_json always writes valid JSON (at least "[]"). */
   presence_list_json(NULL, resp, (size_t)cap);
   return 200;
}

int route_session_attach(const char *session_id, const char *body, char *resp, int cap)
{
   if (!session_id || !session_id[0])
      return err_json(resp, cap, 400, "missing session id");
   cJSON *req = body ? cJSON_Parse(body) : NULL;
   cJSON *js = req ? cJSON_GetObjectItemCaseSensitive(req, "surface") : NULL;
   if (!cJSON_IsString(js) || !js->valuestring[0])
   {
      cJSON_Delete(req);
      return err_json(resp, cap, 400, "missing surface");
   }
   char surface[PRESENCE_SURFACE_MAX];
   snprintf(surface, sizeof(surface), "%s", js->valuestring);

   const cJSON *jt = cJSON_GetObjectItemCaseSensitive(req, "target");
   const char *target = (cJSON_IsString(jt) && jt->valuestring[0]) ? jt->valuestring : NULL;
   const cJSON *jo = cJSON_GetObjectItemCaseSensitive(req, "owner");
   const char *owner = (cJSON_IsString(jo) && jo->valuestring[0]) ? jo->valuestring : NULL;
   /* A browser's explicit attach precedes preferences/history and its first
    * turn. Admit the canonical owner here, before acknowledging a live surface;
    * the in-memory presence registry cannot establish durable ownership. */
   const request_context_t *context = request_context_get();
   if (!strcmp(surface, "webchat") && context && context->vault_transport == ATTEST_WEBCHAT_TRUSTED)
   {
      const char *actor = context->vault_principal;
      if (!actor[0] || strlen(session_id) >= PRESENCE_SESSION_ID_MAX)
      {
         cJSON_Delete(req);
         return err_json(resp, cap, 400, "invalid browser session owner or id");
      }
      if (owner && strcmp(owner, actor))
      {
         cJSON_Delete(req);
         return err_json(resp, cap, 403, "browser session owner mismatch");
      }
      db1_server_session_owner_t row;
      int admitted = browser_session_admit_owner(session_id, actor, &row);
      if (admitted == BROWSER_SESSION_UNAVAILABLE)
      {
         cJSON_Delete(req);
         return err_json(resp, cap, 503, "browser session admission unavailable");
      }
      if (admitted == BROWSER_SESSION_FOREIGN)
      {
         cJSON_Delete(req);
         return err_json(resp, cap, 403, "browser session owner mismatch");
      }
      owner = actor;
   }
   const cJSON *jm = cJSON_GetObjectItemCaseSensitive(req, "subscribe_mask");
   unsigned mask = cJSON_IsNumber(jm) ? (unsigned)jm->valuedouble : (unsigned)PRESENCE_EV_ALL;
   const cJSON *jp = cJSON_GetObjectItemCaseSensitive(req, "persistent");
   int persistent = cJSON_IsBool(jp) ? cJSON_IsTrue(jp) : 0;

   char attach_id[64];
   int ok = presence_attach(session_id, owner, surface, target, mask, persistent, attach_id,
                            sizeof(attach_id));
   cJSON_Delete(req);
   if (!ok)
      return err_json(resp, cap, 409, "attach refused (owner mismatch or registry full)");

   /* Build from the /v1/sessions/ prefix literal (a documented templated-path
    * prefix) rather than a single percent-s-bearing events-route literal, so
    * the api-conformance scanner does not mistake this URL builder for a route
    * declaration that lacks a spec entry. */
   char events_url[256];
   snprintf(events_url, sizeof(events_url), "%s%s/events", "/v1/sessions/", session_id);
   cJSON *o = cJSON_CreateObject();
   cJSON_AddStringToObject(o, "session_id", session_id);
   cJSON_AddStringToObject(o, "attach_id", attach_id);
   cJSON_AddStringToObject(o, "events_url", events_url);
   return emit(resp, cap, o);
}

int route_session_detach(const char *session_id, const char *body, char *resp, int cap)
{
   if (!session_id || !session_id[0])
      return err_json(resp, cap, 400, "missing session id");
   cJSON *req = body ? cJSON_Parse(body) : NULL;
   cJSON *ja = req ? cJSON_GetObjectItemCaseSensitive(req, "attach_id") : NULL;
   if (!cJSON_IsString(ja) || !ja->valuestring[0])
   {
      cJSON_Delete(req);
      return err_json(resp, cap, 400, "missing attach_id");
   }
   int ok = presence_detach(session_id, ja->valuestring);
   cJSON_Delete(req);
   if (!ok)
      return err_json(resp, cap, 404, "no such attachment");
   cJSON *o = cJSON_CreateObject();
   cJSON_AddBoolToObject(o, "detached", 1);
   return emit(resp, cap, o);
}
