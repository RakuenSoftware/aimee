/* server_http_config_routes.c: split from server_http.c into a real translation unit
 * (was server_http_config_routes.inc, textually included only to stay under the
 * line-check ceiling). Cross-TU declarations live in the module header. */
#ifndef _GNU_SOURCE /* strcasestr/memmem are GNU extensions (container gcc) */
#define _GNU_SOURCE
#endif
#include "server_http_internal.h"
#include "appliance_admin.h"
#include "cli_command_defs.h"  /* the command catalogue served in the CLI manifest */
#include "cli_dispatch_defs.h" /* cmd/verb -> method rows, served alongside it */
#include "cli_marshal_defs.h"  /* which methods need no request body */
#include "cli_argspec_defs.h"  /* how words after the command become fields */
#include "../server_native_tools.h"
#include "../server_native_runtime_helpers.h"
#include "server_http.h"
#include "server.h"         /* CAP_* / CAPS_* capability bits, server_capability_for_method */
#include "server_conn_io.h" /* transport-aware fd I/O (native-TLS phase 1) */
#include "server_tls.h"     /* native TLS termination (phase 1b) */
#include "modules/workspace/workspace_runner_registry.h" /* ws_runner_registry_poll/_respond for the /v1 reverse channel */
#include "modules/git/git_oauth_device.h" /* GitLab/Gitea device-flow (relocated route handlers) */
#include "modules/git/git_oauth_github.h" /* GitHub device + web (redirect) flow (relocated handlers) */
#include "modules/git/git_oauth_gh.h"     /* zero-config GitHub sign-in via the bundled gh CLI */
#include "deploy_apply.h"       /* server-orchestrated container deploy (relocated handlers) */
#include "shutdown_forensics.h" /* authenticated remote shutdown diagnostics */
#include <limits.h>
#include <time.h>
#include "persona.h"
#if AIMEE_WITH_ROUNDTABLE
#include "roundtable_preset.h"
#endif
#include "role_templates.h"
#include <aimee/delegates/delegate_launch_args.h>
#include "util.h" /* safe_strdup, aimee_base64_* */
#include "cli_session_pty.h"
#include "aimee_home.h"
#include "command_registry.h"
#include "headers/module_commands.h"
#include "request_context.h"
#include "config.h"
#include "prompts.h"
#include <aimee/delegates/delegate_role.h>
#include "log.h"
#include "aimee_version.h"
#include "openai_shape.h"
#include "ingress_preinject.h"
#include "../openapi_server_data.h" /* AIMEE_OPENAPI_SERVER_YAML_STR (generated from api/openapi-server-v1.yaml) */
#include "openai_runs_store.h"
#if AIMEE_WITH_ROUNDTABLE
#include "roundtable_pipeline_capture.h" /* pipeline op-run capture seam (#18/#20) */
#endif
#include "presence.h"
#include "request_context.h"
#include "server_http_identity.h"   /* WP-C.0 attested-identity capture/threading */
#include "../server_workflow_api.h" /* W7: /v1/workflow read+author handlers */
#include "wfe_scheduler.h"          /* wfe_scheduler_notify — resume the autonomy driver */
#include "cJSON.h"
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include <stdatomic.h>

cJSON *persona_to_json(const persona_t *p)
{
   cJSON *o = cJSON_CreateObject();
   cJSON_AddStringToObject(o, "name", p->name);
   cJSON_AddStringToObject(o, "description", p->description);
   cJSON *roles = cJSON_AddArrayToObject(o, "roles");
   for (int i = 0; i < p->roles_count; i++)
      cJSON_AddItemToArray(roles, cJSON_CreateString(p->roles[i]));
   cJSON_AddStringToObject(o, "check_role", p->check_role);
   cJSON_AddStringToObject(o, "check_marker", p->check_marker);
   cJSON_AddStringToObject(o, "delegates", p->delegates);
   cJSON_AddBoolToObject(o, "builtin", p->builtin);
   /* Full prose so clients can show/round-trip a persona for editing. Built-ins
    * loaded via the code fallback (no file) carry NULL prose; emit "" there. */
   cJSON_AddStringToObject(o, "persona", p->persona_text ? p->persona_text : "");
   cJSON_AddStringToObject(o, "principles", p->principles_text ? p->principles_text : "");
   cJSON_AddStringToObject(o, "brief", p->brief_text ? p->brief_text : "");
   return o;
}

/* Parse a persona create/edit request body into *out (zeroed first). Heap prose
 * fields are owned by the caller (persona_free). `url_name`, when non-empty
 * (from PUT /v1/personas/<name>), takes precedence over a body "name". Returns 0
 * on success; -1 with *errmsg set on a validation error. */
static int persona_from_json(const char *body, const char *url_name, persona_t *out,
                             const char **errmsg)
{
   memset(out, 0, sizeof(*out));
   cJSON *req = body ? cJSON_Parse(body) : NULL;
   if (!req)
   {
      *errmsg = "invalid JSON body";
      return -1;
   }
   const char *name = (url_name && url_name[0]) ? url_name : NULL;
   if (!name)
   {
      cJSON *jn = cJSON_GetObjectItemCaseSensitive(req, "name");
      name = cJSON_IsString(jn) ? jn->valuestring : NULL;
   }
   if (!name || !persona_name_valid(name))
   {
      cJSON_Delete(req);
      *errmsg = "missing or invalid persona name";
      return -1;
   }
   snprintf(out->name, sizeof(out->name), "%s", name);

   cJSON *d = cJSON_GetObjectItemCaseSensitive(req, "description");
   if (cJSON_IsString(d))
      snprintf(out->description, sizeof(out->description), "%s", d->valuestring);
   cJSON *dg = cJSON_GetObjectItemCaseSensitive(req, "delegates");
   if (cJSON_IsString(dg) && dg->valuestring[0])
      snprintf(out->delegates, sizeof(out->delegates), "%s", dg->valuestring);
   else
      snprintf(out->delegates, sizeof(out->delegates), "%s", PERSONA_DELEGATES_FULL);
   cJSON *cr = cJSON_GetObjectItemCaseSensitive(req, "check_role");
   if (cJSON_IsString(cr))
      snprintf(out->check_role, sizeof(out->check_role), "%s", cr->valuestring);
   cJSON *cm = cJSON_GetObjectItemCaseSensitive(req, "check_marker");
   if (cJSON_IsString(cm))
      snprintf(out->check_marker, sizeof(out->check_marker), "%s", cm->valuestring);
   cJSON *roles = cJSON_GetObjectItemCaseSensitive(req, "roles");
   if (cJSON_IsArray(roles))
   {
      cJSON *r = NULL;
      cJSON_ArrayForEach(r, roles)
      {
         if (cJSON_IsString(r) && out->roles_count < PERSONA_MAX_ROLES)
            snprintf(out->roles[out->roles_count++], PERSONA_NAME_MAX, "%s", r->valuestring);
      }
   }
   cJSON *pt = cJSON_GetObjectItemCaseSensitive(req, "persona");
   if (cJSON_IsString(pt) && pt->valuestring[0])
      out->persona_text = safe_strdup(pt->valuestring);
   cJSON *pr = cJSON_GetObjectItemCaseSensitive(req, "principles");
   if (cJSON_IsString(pr) && pr->valuestring[0])
      out->principles_text = safe_strdup(pr->valuestring);
   cJSON *br = cJSON_GetObjectItemCaseSensitive(req, "brief");
   if (cJSON_IsString(br) && br->valuestring[0])
      out->brief_text = safe_strdup(br->valuestring);
   cJSON_Delete(req);
   return 0;
}

/* ── routes ─────────────────────────────────────────────────────────────── */

int route_personas_list(char *resp, int cap)
{
   char names[PERSONA_MAX_NAMES][PERSONA_NAME_MAX];
   int n = persona_list(NULL, names, PERSONA_MAX_NAMES);
   cJSON *root = cJSON_CreateObject();
   cJSON *arr = cJSON_AddArrayToObject(root, "personas");
   for (int i = 0; i < n; i++)
   {
      persona_t p;
      if (persona_load(NULL, names[i], &p) != 0)
         continue;
      cJSON *item = cJSON_CreateObject();
      cJSON_AddStringToObject(item, "name", p.name);
      cJSON_AddStringToObject(item, "description", p.description);
      cJSON_AddBoolToObject(item, "builtin", p.builtin);
      cJSON_AddItemToArray(arr, item);
      persona_free(&p);
   }
   return emit(resp, cap, root);
}

/* The active durable-default persona (resolved server-side from config/env), so
 * non-session clients (e.g. `aimee manuscript check`) never read config files. */
int route_persona_current(char *resp, int cap)
{
   const char *name = aimee_mode_to_string(config_current_mode());
   persona_t p;
   persona_load(NULL, name, &p);
   int rc = emit(resp, cap, persona_to_json(&p));
   persona_free(&p);
   return rc;
}

int route_persona_show(const char *name, char *resp, int cap)
{
   if (!name || !name[0])
      return err_json(resp, cap, 400, "missing persona name");
   if (!persona_is_builtin(name))
   {
      char path[PERSONA_PATH_MAX];
      if (persona_path(NULL, name, path, sizeof(path)) != 0)
         return err_json(resp, cap, 404, "no such persona");
   }
   persona_t p;
   if (persona_load(NULL, name, &p) != 0)
      return err_json(resp, cap, 500, "load failed");
   int rc = emit(resp, cap, persona_to_json(&p));
   persona_free(&p);
   return rc;
}

/* Create or edit a persona: write <config>/personas/<name>.md from the request
 * body, then return the reloaded persona (config is the source of truth). Used
 * by POST /v1/personas (name in body) and PUT /v1/personas/<name>. Editing a
 * built-in name writes an override file the built-in default falls back to when
 * removed. */
int route_persona_upsert(const char *url_name, const char *body, char *resp, int cap)
{
   persona_t p;
   const char *errmsg = NULL;
   if (persona_from_json(body, url_name, &p, &errmsg) != 0)
      return err_json(resp, cap, 400, errmsg ? errmsg : "bad request");
   int wrote = persona_write(&p);
   persona_free(&p);
   if (wrote != 0)
      return err_json(resp, cap, 500, "failed to write persona");
   persona_t loaded;
   persona_load(NULL, p.name, &loaded);
   int rc = emit(resp, cap, persona_to_json(&loaded));
   persona_free(&loaded);
   return rc;
}

/* Remove a user-level persona file (DELETE /v1/personas/<name>). For a built-in
 * this resets it to the code default; for a custom persona it deletes it. */
int route_persona_remove(const char *name, char *resp, int cap)
{
   if (!name || !persona_name_valid(name))
      return err_json(resp, cap, 400, "invalid persona name");
   if (persona_delete(name) != 0)
      return err_json(resp, cap, 404, "no user persona file to remove");
   cJSON *o = cJSON_CreateObject();
   cJSON_AddStringToObject(o, "name", name);
   cJSON_AddBoolToObject(o, "deleted", 1);
   return emit(resp, cap, o);
}

/* ── delegate role templates (the delegate analog of personas) ───────────── */

int route_role_templates_list(char *resp, int cap)
{
   char names[ROLE_TEMPLATE_MAX_ROLES][ROLE_TEMPLATE_NAME_MAX];
   int n = role_template_list(NULL, names, ROLE_TEMPLATE_MAX_ROLES);
   cJSON *root = cJSON_CreateObject();
   cJSON *arr = cJSON_AddArrayToObject(root, "role_templates");
   for (int i = 0; i < n; i++)
      cJSON_AddItemToArray(arr, cJSON_CreateString(names[i]));
   return emit(resp, cap, root);
}

int route_role_template_show(const char *name, char *resp, int cap)
{
   if (!name || !name[0])
      return err_json(resp, cap, 400, "missing role name");
   char *raw = role_template_read_raw(NULL, name);
   if (!raw)
      return err_json(resp, cap, 404, "no such role template");
   cJSON *o = cJSON_CreateObject();
   cJSON_AddStringToObject(o, "role", name);
   cJSON_AddStringToObject(o, "content", raw);
   /* Surface the per-role turn cap structurally so the Personas tab can render it
    * as a dedicated field (edited via the `max_turns:` frontmatter in `content`).
    * -1 = infinite, the default. */
   cJSON_AddNumberToObject(o, "max_turns", role_template_max_turns(name));

   /* What this role may do, resolved the same way a delegate resolves it.
    *
    * Structural rather than left in `content`, because the interesting part is
    * not what the operator WROTE but what it came to: a permission with nothing
    * enforcing it, or a tool the set withholds, is invisible in the frontmatter
    * and is exactly what someone reading this wants to know. Until now it went
    * to a log line and nowhere else. */
   {
      delegate_permissions_t perms;
      char *definition = role_template_frontmatter(NULL, name);
      int rc = delegate_permissions_for_role(name, definition, &perms);
      free(definition);

      cJSON *p = cJSON_AddObjectToObject(o, "permissions");
      /* A role whose permissions will not resolve holds NONE, and a delegate for
         it is refused. Say so here rather than showing an empty set that reads
         like a role which simply grants nothing. */
      cJSON_AddBoolToObject(p, "resolved", rc == 0);
      cJSON *held = cJSON_AddArrayToObject(p, "held");
      for (int i = 0; rc == 0 && i < perms.count; i++)
      {
         cJSON *g = cJSON_CreateObject();
         cJSON_AddStringToObject(g, "name", perms.grants[i].name);
         cJSON_AddStringToObject(g, "enforced_at", perms.grants[i].enforced_at);
         cJSON *scopes = cJSON_AddArrayToObject(g, "scopes");
         for (int j = 0; j < perms.grants[i].scope_count; j++)
            cJSON_AddItemToArray(scopes, cJSON_CreateString(perms.grants[i].scopes[j]));
         cJSON_AddItemToArray(held, g);
      }
      cJSON *unenforced = cJSON_AddArrayToObject(p, "unenforced");
      for (int i = 0; rc == 0 && i < perms.unenforced_count; i++)
         cJSON_AddItemToArray(unenforced, cJSON_CreateString(perms.unenforced[i]));
      cJSON *denied = cJSON_AddArrayToObject(p, "denied_tools");
      for (int i = 0; rc == 0 && i < perms.denied_tool_count; i++)
         cJSON_AddItemToArray(denied, cJSON_CreateString(perms.denied_tools[i]));
   }

   free(raw);
   return emit(resp, cap, o);
}

int route_role_template_upsert(const char *name, const char *body, char *resp, int cap)
{
   if (!role_template_name_valid(name))
      return err_json(resp, cap, 400, "invalid role name");
   cJSON *req = body ? cJSON_Parse(body) : NULL;
   cJSON *jc = req ? cJSON_GetObjectItemCaseSensitive(req, "content") : NULL;
   if (!cJSON_IsString(jc))
   {
      cJSON_Delete(req);
      return err_json(resp, cap, 400, "missing 'content' string");
   }
   int rc = role_template_write(name, jc->valuestring);
   cJSON_Delete(req);
   if (rc != 0)
      return err_json(resp, cap, 500, "failed to write role template");
   char *raw = role_template_read_raw(NULL, name);
   cJSON *o = cJSON_CreateObject();
   cJSON_AddStringToObject(o, "role", name);
   cJSON_AddStringToObject(o, "content", raw ? raw : "");
   free(raw);
   return emit(resp, cap, o);
}

int route_role_template_remove(const char *name, char *resp, int cap)
{
   if (!role_template_name_valid(name))
      return err_json(resp, cap, 400, "invalid role name");
   if (role_template_delete(name) != 0)
      return err_json(resp, cap, 404, "no user role template to remove");
   cJSON *o = cJSON_CreateObject();
   cJSON_AddStringToObject(o, "role", name);
   cJSON_AddBoolToObject(o, "deleted", 1);
   return emit(resp, cap, o);
}

#if AIMEE_WITH_ROUNDTABLE
/* ── named roundtable presets (the roundtable analog of personas) ─────────────
 * Presets are stored one-per-file as JSON (roundtable_preset.{c,h}); the active
 * one is named by config.roundtable_default and its values are mirrored into the
 * live ensemble and roundtable config that the runtime reads. */

/* The current active-preset name (config.roundtable_default), or "" if none. */
static void rt_active_name(char *out, size_t out_n)
{
   if (!out || !out_n)
      return;
   out[0] = '\0';
   snprintf(out, out_n, "%s", config_roundtable_default());
   if (out[0])
      return;
   /* An unset roundtable.default does NOT mean "no active panel":
    * roundtable_preset_resolve_runtime falls back to the preset literally named
    * "default", which is the one the image seeds. Reporting "" here made the tab
    * show no preset as active even though reviews were resolving through it, so
    * report the same name resolution would actually pick. */
   roundtable_preset_t p;
   if (roundtable_preset_load("default", &p) == 0)
      snprintf(out, out_n, "default");
}

int route_roundtables_list(char *resp, int cap)
{
   enum
   {
      RT_LIST_MAX = 128
   };
   char names[RT_LIST_MAX][RT_PRESET_NAME_MAX];
   int n = roundtable_preset_list(names, RT_LIST_MAX);
   char active[RT_PRESET_NAME_MAX];
   rt_active_name(active, sizeof(active));

   cJSON *root = cJSON_CreateObject();
   cJSON *arr = cJSON_AddArrayToObject(root, "roundtables");
   for (int i = 0; i < n; i++)
   {
      roundtable_preset_t p;
      cJSON *item = cJSON_CreateObject();
      cJSON_AddStringToObject(item, "name", names[i]);
      if (roundtable_preset_load(names[i], &p) == 0)
         cJSON_AddStringToObject(item, "description", p.description);
      cJSON_AddBoolToObject(item, "active", active[0] && strcmp(active, names[i]) == 0 ? 1 : 0);
      cJSON_AddItemToArray(arr, item);
   }
   /* Empty store: surface an implicit "default" synthesized from today's live
    * config so the GUI opens showing the effective roundtable rather than blank.
    * It is materialized only — saving it (PUT) is what writes a file. */
   if (n == 0)
   {
      const char *implicit = active[0] ? active : "default";
      cJSON *item = cJSON_CreateObject();
      cJSON_AddStringToObject(item, "name", implicit);
      cJSON_AddStringToObject(item, "description", "current configuration (unsaved)");
      cJSON_AddBoolToObject(item, "active", 1);
      cJSON_AddBoolToObject(item, "synthesized", 1);
      cJSON_AddItemToArray(arr, item);
   }
   cJSON_AddStringToObject(root, "active", active);
   return emit(resp, cap, root);
}

int route_roundtable_show(const char *name, char *resp, int cap)
{
   if (!name || !name[0])
      return err_json(resp, cap, 400, "missing preset name");
   if (!roundtable_preset_name_valid(name))
      return err_json(resp, cap, 400, "invalid preset name");
   roundtable_preset_t p;
   if (roundtable_preset_load(name, &p) != 0)
   {
      /* Fall back to a synthesized preset from the live config when the store is
       * empty, so the implicit "default" shown by the list is fetchable. */
      char names[1][RT_PRESET_NAME_MAX];
      if (roundtable_preset_list(names, 1) == 0)
      {
         roundtable_preset_from_current_config(name, &p);
         cJSON *j = roundtable_preset_to_json(&p);
         cJSON_AddBoolToObject(j, "synthesized", 1);
         return emit(resp, cap, j);
      }
      return err_json(resp, cap, 404, "no such roundtable preset");
   }
   return emit(resp, cap, roundtable_preset_to_json(&p));
}

/* Roundtable definitions are execution policy, not ordinary agent-writable
 * configuration. CAP_SESSION_ADMIN alone is insufficient because every local
 * UDS peer receives CAPS_ALL. Require the separately attested browser operator
 * identity as well: X-Aimee-Webuser is accepted only when authenticated with
 * root UDS peer by server_http_identity_capture(), and only the appliance's
 * bootstrap administrator may mutate global policy. A shell/delegate/agent
 * using the UDS is attributed as uid:<n> and therefore remains read-only. */
/* Resolve the appliance administrator's webuser name into `out`.
 *
 * This gate used to hardcode "admin", which is the one account guaranteed NOT to
 * be the administrator on a set-up appliance: the documented flow replaces the
 * generated bootstrap login with an operator account, and runtime-web records
 * that account in <home>/webchat/bootstrap-replaced. An operator who completed
 * setup as any other name was locked out of every roundtable policy mutation on
 * their own appliance. Read the same records runtime-web's adminUsername() does,
 * in the same order, so the two layers cannot disagree — a mismatch would let the
 * browser offer an action the server then refuses. */
int route_roundtable_mutation_authorized(const char *principal)
{
   return appliance_admin_principal_authorized(principal);
}

int roundtable_policy_config_key(const char *key)
{
   return key && strncmp(key, "roundtable.", 11) == 0;
}

static int require_roundtable_operator(char *resp, int cap)
{
   if (route_roundtable_mutation_authorized(server_http_identity_principal()))
      return 0;
   return err_json(resp, cap, 403,
                   "roundtable changes require the authenticated appliance administrator");
}

/* Create (POST, name in body) or edit (PUT /v1/roundtables/<name>) a preset. If
 * the saved preset is the active one, re-apply it so live config stays in sync. */
int route_roundtable_upsert(const char *url_name, const char *body, char *resp, int cap)
{
   int denied = require_roundtable_operator(resp, cap);
   if (denied)
      return denied;
   roundtable_preset_t p;
   const char *errmsg = NULL;
   if (roundtable_preset_from_json(body, url_name, &p, &errmsg) != 0)
      return err_json(resp, cap, 400, errmsg ? errmsg : "bad request");
   if (roundtable_preset_save(&p) != 0)
      return err_json(resp, cap, 500, "failed to write roundtable preset");
   char active[RT_PRESET_NAME_MAX];
   rt_active_name(active, sizeof(active));
   if (active[0] && strcmp(active, p.name) == 0)
      (void)roundtable_preset_apply_to_config(p.name, NULL, 0);
   roundtable_preset_t loaded;
   if (roundtable_preset_load(p.name, &loaded) != 0)
      return err_json(resp, cap, 500, "failed to reload roundtable preset");
   return emit(resp, cap, roundtable_preset_to_json(&loaded));
}

int route_roundtable_remove(const char *name, char *resp, int cap)
{
   int denied = require_roundtable_operator(resp, cap);
   if (denied)
      return denied;
   if (!name || !roundtable_preset_name_valid(name))
      return err_json(resp, cap, 400, "invalid preset name");
   if (roundtable_preset_delete(name) != 0)
      return err_json(resp, cap, 404, "no roundtable preset to remove");
   cJSON *o = cJSON_CreateObject();
   cJSON_AddStringToObject(o, "name", name);
   cJSON_AddBoolToObject(o, "deleted", 1);
   return emit(resp, cap, o);
}

/* POST /v1/roundtables/active {name}: make a preset the active roundtable — copy
 * its values into the live ensemble/roundtable config and persist. */
int route_roundtable_set_active(const char *body, char *resp, int cap)
{
   int denied = require_roundtable_operator(resp, cap);
   if (denied)
      return denied;
   cJSON *req = body ? cJSON_Parse(body) : NULL;
   cJSON *jn = req ? cJSON_GetObjectItemCaseSensitive(req, "name") : NULL;
   char name[RT_PRESET_NAME_MAX] = {0};
   if (cJSON_IsString(jn) && jn->valuestring)
      snprintf(name, sizeof(name), "%s", jn->valuestring);
   cJSON_Delete(req);
   if (!name[0] || !roundtable_preset_name_valid(name))
      return err_json(resp, cap, 400, "missing or invalid preset name");
   char err[128];
   if (roundtable_preset_apply_to_config(name, err, sizeof(err)) != 0)
      return err_json(resp, cap, 404, err[0] ? err : "could not activate preset");
   cJSON *o = cJSON_CreateObject();
   cJSON_AddStringToObject(o, "name", name);
   cJSON_AddBoolToObject(o, "active", 1);
   return emit(resp, cap, o);
}
#endif

/* ── query-param helpers + Workflow Actions route adapters ───────────────────
 * Relocated here from server_http_routes.c (referenced by that TU's route table
 * via server_http_internal.h) to keep that file under the line-check ceiling. */

/* Parse an unsigned long query param ("k=v&…") from the request's query string;
 * returns `dflt` when the key is absent or unparseable. */
long rh_query_long(const char *key, long dflt)
{
   const char *q = server_http_identity_query();
   size_t klen = strlen(key);
   for (const char *p = q; p && *p;)
   {
      const char *amp = strchr(p, '&');
      if (strncmp(p, key, klen) == 0 && p[klen] == '=')
      {
         char *end = NULL;
         long v = strtol(p + klen + 1, &end, 10);
         if (end != p + klen + 1)
            return v;
         return dflt;
      }
      if (!amp)
         break;
      p = amp + 1;
   }
   return dflt;
}

/* One hex digit → value, or -1. */
static int rh_hex(char c)
{
   if (c >= '0' && c <= '9')
      return c - '0';
   if (c >= 'a' && c <= 'f')
      return c - 'a' + 10;
   if (c >= 'A' && c <= 'F')
      return c - 'A' + 10;
   return -1;
}

/* Read a percent-decoded string query param into `out` ("" if absent). A path may
 * arrive percent-encoded (encodeURIComponent turns '/' into %2F), so %XX escapes
 * are decoded; a malformed escape is copied literally. */
void rh_query_str(const char *key, char *out, size_t cap)
{
   if (cap)
      out[0] = '\0';
   const char *q = server_http_identity_query();
   size_t klen = strlen(key);
   for (const char *p = q; p && *p;)
   {
      const char *amp = strchr(p, '&');
      if (strncmp(p, key, klen) == 0 && p[klen] == '=')
      {
         const char *v = p + klen + 1;
         const char *end = amp ? amp : v + strlen(v);
         size_t o = 0;
         for (const char *s = v; s < end && cap && o + 1 < cap; s++)
         {
            int hi, lo;
            if (*s == '%' && s + 2 < end && (hi = rh_hex(s[1])) >= 0 && (lo = rh_hex(s[2])) >= 0)
            {
               out[o++] = (char)((hi << 4) | lo);
               s += 2;
            }
            else
            {
               out[o++] = *s;
            }
         }
         if (cap)
            out[o] = '\0';
         return;
      }
      if (!amp)
         break;
      p = amp + 1;
   }
}

/* Lifecycle mutations. The route cap (CAP_DASHBOARD_READ) admits owners; operator
 * status (CAP_WORKFLOW_ADMIN on the connection) lifts the owner-only restriction
 * inside the wf_api_* handler. */
#define RH_WF_IS_OPERATOR() ((g_rpc_conn_caps & CAP_WORKFLOW_ADMIN) != 0)
int rh_wf_item_pause(const route_req_t *rq, char *resp, int cap)
{
   return wf_api_item_pause(rq->id, RH_WF_IS_OPERATOR(), resp, cap);
}
int rh_wf_item_resume(const route_req_t *rq, char *resp, int cap)
{
   int rc = wf_api_item_resume(rq->id, RH_WF_IS_OPERATOR(), resp, cap);
   if (rc >= 200 && rc < 300)
      wfe_scheduler_notify(); /* wake the driver so the resumed run advances now */
   return rc;
}
int rh_wf_item_stop(const route_req_t *rq, char *resp, int cap)
{
   return wf_api_item_stop(rq->id, RH_WF_IS_OPERATOR(), resp, cap);
}
int rh_wf_item_delete(const route_req_t *rq, char *resp, int cap)
{
   return wf_api_item_delete(rq->id, RH_WF_IS_OPERATOR(), resp, cap);
}
int rh_wf_repo_tree(const route_req_t *rq, char *resp, int cap)
{
   (void)rq;
   char path[4096];
   rh_query_str("path", path, sizeof path);
   return wf_api_repo_tree(path, resp, cap);
}
int rh_wf_repo_file(const route_req_t *rq, char *resp, int cap)
{
   (void)rq;
   char path[4096];
   rh_query_str("path", path, sizeof path);
   return wf_api_repo_file(path, resp, cap);
}

/* ── GitLab/Gitea OAuth device-flow route handlers ──────────────────────────────
 * Relocated here from server_http_routes.c (referenced by that TU's route table
 * via server_http_internal.h) to keep it under the line-check ceiling. GitHub keeps
 * its dedicated handlers in server_http_routes.c. */

/* The git surface can be disabled at spawn (AIMEE_WEBCHAT_GIT=0); mirrors the
 * static gate in server_http_routes.c so these relocated handlers refuse the same. */
static int device_git_surface_enabled(void)
{
   const char *v = getenv("AIMEE_WEBCHAT_GIT");
   return !(v && v[0] == '0' && v[1] == '\0');
}

/* Resolve the device-flow provider (gitlab/gitea) + optional host from a JSON body.
 * Returns 0 on success, -1 (fills err) on an unknown/missing provider. */
static int device_provider_from_body(const cJSON *body, oauth_dev_provider_t *p, const char **host,
                                     char *err, size_t errlen)
{
   const cJSON *jp = body ? cJSON_GetObjectItemCaseSensitive(body, "provider") : NULL;
   const cJSON *jh = body ? cJSON_GetObjectItemCaseSensitive(body, "host") : NULL;
   const char *pn = (cJSON_IsString(jp) && jp->valuestring) ? jp->valuestring : NULL;
   *host = (cJSON_IsString(jh) && jh->valuestring) ? jh->valuestring : NULL;
   if (!pn || oauth_dev_provider_from_name(pn, p) != 0)
   {
      snprintf(err, errlen, "provider must be gitlab or gitea");
      return -1;
   }
   return 0;
}

int rh_git_oauth_device_start(const route_req_t *rq, char *resp, int cap)
{
   if (!device_git_surface_enabled())
      return err_json(resp, cap, 503, "the git surface is disabled on this server");
   const char *principal = server_http_identity_principal();
   if (!principal || strncmp(principal, "webuser:", 8) != 0)
      return err_json(resp, cap, 403, "git sign-in requires a webchat user");

   cJSON *body = (rq->body && rq->body[0]) ? cJSON_Parse(rq->body) : NULL;
   oauth_dev_provider_t p;
   const char *host = NULL;
   char err[256];
   if (device_provider_from_body(body, &p, &host, err, sizeof(err)) != 0)
   {
      cJSON_Delete(body);
      return err_json(resp, cap, 400, err);
   }
   char user_code[64], verify_uri[256];
   int interval = 5;
   int rc = oauth_dev_start(p, host, principal, user_code, sizeof(user_code), verify_uri,
                            sizeof(verify_uri), &interval, err, sizeof(err));
   cJSON_Delete(body);
   if (rc != 0)
      return err_json(resp, cap, 502, err[0] ? err : "sign-in failed to start");

   cJSON *out = cJSON_CreateObject();
   cJSON_AddBoolToObject(out, "ok", 1);
   cJSON_AddStringToObject(out, "user_code", user_code);
   cJSON_AddStringToObject(out, "verification_uri", verify_uri);
   cJSON_AddNumberToObject(out, "interval", interval);
   char *s = cJSON_PrintUnformatted(out);
   int n = s ? snprintf(resp, (size_t)cap, "%s", s) : -1;
   free(s);
   cJSON_Delete(out);
   return (n > 0 && n < cap) ? 200 : err_json(resp, cap, 500, "response too large");
}

int rh_git_oauth_device_poll(const route_req_t *rq, char *resp, int cap)
{
   if (!device_git_surface_enabled())
      return err_json(resp, cap, 503, "the git surface is disabled on this server");
   const char *principal = server_http_identity_principal();
   if (!principal || strncmp(principal, "webuser:", 8) != 0)
      return err_json(resp, cap, 403, "git sign-in requires a webchat user");

   cJSON *body = (rq->body && rq->body[0]) ? cJSON_Parse(rq->body) : NULL;
   oauth_dev_provider_t p;
   const char *host = NULL;
   char err[256] = "";
   if (device_provider_from_body(body, &p, &host, err, sizeof(err)) != 0)
   {
      cJSON_Delete(body);
      return err_json(resp, cap, 400, err);
   }
   int rc = oauth_dev_poll(p, host, principal, err, sizeof(err));
   cJSON_Delete(body);
   cJSON *out = cJSON_CreateObject();
   cJSON_AddStringToObject(out, "status", rc == 1 ? "done" : rc == 0 ? "pending" : "error");
   if (rc < 0 && err[0])
      cJSON_AddStringToObject(out, "error", err);
   char *s = cJSON_PrintUnformatted(out);
   int n = s ? snprintf(resp, (size_t)cap, "%s", s) : -1;
   free(s);
   cJSON_Delete(out);
   return (n > 0 && n < cap) ? 200 : err_json(resp, cap, 500, "response too large");
}

int rh_git_oauth_device_config(const route_req_t *rq, char *resp, int cap)
{
   if (!device_git_surface_enabled())
      return err_json(resp, cap, 503, "the git surface is disabled on this server");
   const char *principal = server_http_identity_principal();
   if (!principal || strncmp(principal, "webuser:", 8) != 0)
      return err_json(resp, cap, 403, "git sign-in requires a webchat user");

   if (strcmp(rq->method, "POST") == 0)
   {
      cJSON *body = (rq->body && rq->body[0]) ? cJSON_Parse(rq->body) : NULL;
      oauth_dev_provider_t p;
      const char *host = NULL;
      char err[256];
      if (device_provider_from_body(body, &p, &host, err, sizeof(err)) != 0)
      {
         cJSON_Delete(body);
         return err_json(resp, cap, 400, err);
      }
      const cJSON *jid = cJSON_GetObjectItemCaseSensitive(body, "client_id");
      const char *id = (cJSON_IsString(jid) && jid->valuestring) ? jid->valuestring : NULL;
      int rc = (id && id[0]) ? oauth_dev_set_client_id(p, host, id) : -1;
      cJSON_Delete(body);
      if (rc != 0)
         return err_json(resp, cap, 400, "client_id required");
      return snprintf(resp, (size_t)cap, "{\"ok\":true}") < cap
                 ? 200
                 : err_json(resp, cap, 500, "too large");
   }

   char provider[32], host[256];
   rh_query_str("provider", provider, sizeof(provider));
   rh_query_str("host", host, sizeof(host));
   oauth_dev_provider_t p;
   if (oauth_dev_provider_from_name(provider, &p) != 0)
      return err_json(resp, cap, 400, "provider must be gitlab or gitea");
   char id[256];
   int have = oauth_dev_get_client_id(p, host[0] ? host : NULL, id, sizeof(id));
   cJSON *out = cJSON_CreateObject();
   cJSON_AddBoolToObject(out, "configured", have);
   cJSON_AddStringToObject(out, "client_id", have ? id : "");
   char *s = cJSON_PrintUnformatted(out);
   int n = s ? snprintf(resp, (size_t)cap, "%s", s) : -1;
   free(s);
   cJSON_Delete(out);
   return (n > 0 && n < cap) ? 200 : err_json(resp, cap, 500, "response too large");
}

/* ── Relocated from server_http_routes.c (git-oauth-github + deploy handlers) ──
 * Kept beside rh_git_oauth_device_config so the git-sign-in + deploy route
 * handlers live together and server_http_routes.c stays under the line cap. */
/* POST /v1/git/oauth/github/start — begin GitHub device-flow sign-in. Returns
 * {ok, user_code, verification_uri, interval}; 503 if not configured. */
int rh_git_oauth_github_start(const route_req_t *rq, char *resp, int cap)
{
   (void)rq;
   if (!device_git_surface_enabled())
      return err_json(resp, cap, 503, "the git surface is disabled on this server");
   const char *principal = server_http_identity_principal();
   if (!principal || strncmp(principal, "webuser:", 8) != 0)
      return err_json(resp, cap, 403, "git sign-in requires a webchat user");
   char user_code[64], verify_uri[256], err[256];
   int interval = 5;
   int rc;
   if (git_oauth_github_available())
      rc = git_oauth_github_start(principal, user_code, sizeof(user_code), verify_uri,
                                  sizeof(verify_uri), &interval, err, sizeof(err));
   else if (git_oauth_gh_available())
      /* No OAuth App client ID anywhere — fall back to the device flow run
       * through the bundled gh CLI (gh's own public app identity). */
      rc = git_oauth_gh_start(principal, user_code, sizeof(user_code), verify_uri,
                              sizeof(verify_uri), &interval, err, sizeof(err));
   else
      return err_json(resp, cap, 503, "GitHub sign-in is not configured");
   if (rc != 0)
      return err_json(resp, cap, 502, err[0] ? err : "GitHub sign-in failed to start");

   cJSON *out = cJSON_CreateObject();
   cJSON_AddBoolToObject(out, "ok", 1);
   cJSON_AddStringToObject(out, "user_code", user_code);
   cJSON_AddStringToObject(out, "verification_uri", verify_uri);
   cJSON_AddNumberToObject(out, "interval", interval);
   char *s = cJSON_PrintUnformatted(out);
   int n = s ? snprintf(resp, (size_t)cap, "%s", s) : -1;
   free(s);
   cJSON_Delete(out);
   return (n > 0 && n < cap) ? 200 : err_json(resp, cap, 500, "response too large");
}

/* POST /v1/git/oauth/github/poll — poll device-flow completion. Returns
 * {status: "pending"|"done"|"error", error?}. On done the token is stored. */
int rh_git_oauth_github_poll(const route_req_t *rq, char *resp, int cap)
{
   (void)rq;
   if (!device_git_surface_enabled())
      return err_json(resp, cap, 503, "the git surface is disabled on this server");
   const char *principal = server_http_identity_principal();
   if (!principal || strncmp(principal, "webuser:", 8) != 0)
      return err_json(resp, cap, 403, "git sign-in requires a webchat user");

   char err[256] = "";
   /* A gh-CLI session and a native device-flow session never coexist (start
    * picks exactly one), so pending() cleanly steers the poll. */
   int rc = git_oauth_gh_pending() ? git_oauth_gh_poll(principal, err, sizeof(err))
                                   : git_oauth_github_poll(principal, err, sizeof(err));
   cJSON *out = cJSON_CreateObject();
   cJSON_AddStringToObject(out, "status", rc == 1 ? "done" : rc == 0 ? "pending" : "error");
   if (rc < 0 && err[0])
      cJSON_AddStringToObject(out, "error", err);
   char *s = cJSON_PrintUnformatted(out);
   int n = s ? snprintf(resp, (size_t)cap, "%s", s) : -1;
   free(s);
   cJSON_Delete(out);
   return (n > 0 && n < cap) ? 200 : err_json(resp, cap, 500, "response too large");
}

/* GET/POST /v1/git/oauth/github/config — read or set the GitHub OAuth App client
 * ID from the UI (public; persisted server-side), so the "Sign in with GitHub"
 * button can be configured without touching env vars. */
int rh_git_oauth_github_config(const route_req_t *rq, char *resp, int cap)
{
   if (!device_git_surface_enabled())
      return err_json(resp, cap, 503, "the git surface is disabled on this server");
   const char *principal = server_http_identity_principal();
   if (!principal || strncmp(principal, "webuser:", 8) != 0)
      return err_json(resp, cap, 403, "git sign-in requires a webchat user");

   if (strcmp(rq->method, "POST") == 0)
   {
      cJSON *body = (rq->body && rq->body[0]) ? cJSON_Parse(rq->body) : NULL;
      const cJSON *jid = body ? cJSON_GetObjectItemCaseSensitive(body, "client_id") : NULL;
      const char *id = (cJSON_IsString(jid) && jid->valuestring) ? jid->valuestring : NULL;
      /* client_secret is optional: setting it enables the seamless web (redirect)
       * flow. It is write-only (sealed in the vault, never read back). */
      const cJSON *jsec = body ? cJSON_GetObjectItemCaseSensitive(body, "client_secret") : NULL;
      const char *secret = (cJSON_IsString(jsec) && jsec->valuestring) ? jsec->valuestring : NULL;
      int rc = (id && id[0]) ? git_oauth_github_set_client_id(id) : 0;
      if (rc == 0 && secret && secret[0])
         rc = git_oauth_github_set_client_secret(secret);
      cJSON_Delete(body);
      if (rc != 0)
         return err_json(resp, cap, 400, "client_id required");
      return snprintf(resp, (size_t)cap, "{\"ok\":true}") < cap
                 ? 200
                 : err_json(resp, cap, 500, "too large");
   }

   /* GET → report whether configured (the client ID is public, so return it) and
    * whether the seamless web flow is available (a client secret is set). */
   char id[256];
   int have = git_oauth_github_get_client_id(id, sizeof(id));
   cJSON *out = cJSON_CreateObject();
   /* The bundled gh CLI makes sign-in work with no OAuth App configured, so it
    * counts as configured (the wizard's button lights up out of the box). */
   cJSON_AddBoolToObject(out, "configured", have || git_oauth_gh_available());
   cJSON_AddStringToObject(out, "client_id", have ? id : "");
   cJSON_AddBoolToObject(out, "web", git_oauth_github_web_available());
   char *s = cJSON_PrintUnformatted(out);
   int n = s ? snprintf(resp, (size_t)cap, "%s", s) : -1;
   free(s);
   cJSON_Delete(out);
   return (n > 0 && n < cap) ? 200 : err_json(resp, cap, 500, "response too large");
}

/* POST /v1/git/oauth/github/web/start {redirect_uri} — begin the web
 * (authorization-code) sign-in. Returns {ok, authorize_url} for the browser to
 * navigate to; the caller derives redirect_uri from its public origin. */
int rh_git_oauth_github_web_start(const route_req_t *rq, char *resp, int cap)
{
   if (!device_git_surface_enabled())
      return err_json(resp, cap, 503, "the git surface is disabled on this server");
   const char *principal = server_http_identity_principal();
   if (!principal || strncmp(principal, "webuser:", 8) != 0)
      return err_json(resp, cap, 403, "git sign-in requires a webchat user");

   cJSON *body = (rq->body && rq->body[0]) ? cJSON_Parse(rq->body) : NULL;
   const cJSON *jr = body ? cJSON_GetObjectItemCaseSensitive(body, "redirect_uri") : NULL;
   const char *redirect = (cJSON_IsString(jr) && jr->valuestring) ? jr->valuestring : NULL;
   char url[1280], err[256];
   int rc = git_oauth_github_web_start(principal, redirect, url, sizeof(url), err, sizeof(err));
   cJSON_Delete(body);
   if (rc != 0)
      return err_json(resp, cap, 400, err[0] ? err : "could not start GitHub sign-in");

   cJSON *out = cJSON_CreateObject();
   cJSON_AddBoolToObject(out, "ok", 1);
   cJSON_AddStringToObject(out, "authorize_url", url);
   char *s = cJSON_PrintUnformatted(out);
   int n = s ? snprintf(resp, (size_t)cap, "%s", s) : -1;
   free(s);
   cJSON_Delete(out);
   return (n > 0 && n < cap) ? 200 : err_json(resp, cap, 500, "response too large");
}

/* POST /v1/git/oauth/github/web/callback {code, state} — complete the web flow:
 * exchange the code for a token and store the github.com credential. Returns
 * {status: "done"|"error", error?}. */
int rh_git_oauth_github_web_callback(const route_req_t *rq, char *resp, int cap)
{
   if (!device_git_surface_enabled())
      return err_json(resp, cap, 503, "the git surface is disabled on this server");
   const char *principal = server_http_identity_principal();
   if (!principal || strncmp(principal, "webuser:", 8) != 0)
      return err_json(resp, cap, 403, "git sign-in requires a webchat user");

   cJSON *body = (rq->body && rq->body[0]) ? cJSON_Parse(rq->body) : NULL;
   const cJSON *jc = body ? cJSON_GetObjectItemCaseSensitive(body, "code") : NULL;
   const cJSON *js = body ? cJSON_GetObjectItemCaseSensitive(body, "state") : NULL;
   const char *code = (cJSON_IsString(jc) && jc->valuestring) ? jc->valuestring : NULL;
   const char *state = (cJSON_IsString(js) && js->valuestring) ? js->valuestring : NULL;
   char err[256] = "";
   int rc = git_oauth_github_web_callback(principal, code, state, err, sizeof(err));
   cJSON_Delete(body);

   cJSON *out = cJSON_CreateObject();
   cJSON_AddStringToObject(out, "status", rc == 0 ? "done" : "error");
   if (rc != 0 && err[0])
      cJSON_AddStringToObject(out, "error", err);
   char *s = cJSON_PrintUnformatted(out);
   int n = s ? snprintf(resp, (size_t)cap, "%s", s) : -1;
   free(s);
   cJSON_Delete(out);
   return (n > 0 && n < cap) ? 200 : err_json(resp, cap, 500, "response too large");
}

/* Both deploy routes require the server-orchestrated deploy to be enabled (the
 * deploy compose mounts the Docker socket + managed compose file and sets
 * AIMEE_DEPLOY_ENABLED=1) and a webchat user identity (same gate as the wizard's
 * git routes). Returns 0 when allowed, else an HTTP status already written. */
static int deploy_route_guard(char *resp, int cap)
{
   if (!deploy_apply_enabled())
      return err_json(resp, cap, 503,
                      "server-orchestrated deploy is disabled (no Docker socket / "
                      "AIMEE_DEPLOY_ENABLED)");
   const char *principal = server_http_identity_principal();
   if (!principal || strncmp(principal, "webuser:", 8) != 0)
      return err_json(resp, cap, 403, "deploy requires a webchat user");
   return 0;
}

/* POST /v1/deploy/apply — bring up the managed sibling services (aimee-kb +
 * aimee-llm) for the current wizard config via `docker compose up -d`
 * on a background thread. The response also carries the authenticated first
 * user's recoverable enrollment state and, until pairing, its bearer. */
int rh_deploy_apply(const route_req_t *rq, char *resp, int cap)
{
   (void)rq;
   int g = deploy_route_guard(resp, cap);
   if (g)
      return g;

   /* Deploy and first-user authorization are one wizard operation.  Claim the
    * authenticated browser identity before touching Docker so a stack can never
    * come up in the old half-provisioned state (services running, but no usable
    * remote owner). The returned bearer is enrollment-only; /v1/cert/sign binds
    * it to the client's CSR-produced mTLS certificate and activates `full`. */
   char enrollment_bearer[65] = "";
   const char *principal = server_http_identity_principal();
   int enrollment =
       server_http_first_user_bootstrap(principal, enrollment_bearer, sizeof(enrollment_bearer));
   if (enrollment == -2)
      return err_json(resp, cap, 403, "this appliance already belongs to its first setup user");
   if (enrollment < 0)
      return err_json(resp, cap, 500,
                      "could not provision the first user (bearer, mTLS, and full-write grant)");

   int rc = deploy_apply_start();
   if (rc < 0)
      return err_json(resp, cap, 500, "could not start the deploy");

   int tls_port = config_server_api_tls_port();
   cJSON *out = cJSON_CreateObject();
   cJSON *pairing = out ? cJSON_AddObjectToObject(out, "enrollment") : NULL;
   if (!out || !pairing)
   {
      cJSON_Delete(out);
      return err_json(resp, cap, 500, "out of memory");
   }
   cJSON_AddBoolToObject(out, "ok", 1);
   cJSON_AddStringToObject(out, "status", rc == 1 ? "running" : "started");
   cJSON_AddStringToObject(pairing, "state", enrollment == 1 ? "paired" : "ready");
   cJSON_AddStringToObject(pairing, "principal", principal);
   cJSON_AddStringToObject(pairing, "tier", "full");
   cJSON_AddBoolToObject(pairing, "mtls", 1);
   cJSON_AddNumberToObject(pairing, "tls_port", tls_port > 0 ? tls_port : 8743);
   if (enrollment == 0)
      cJSON_AddStringToObject(pairing, "bearer_token", enrollment_bearer);
   return emit(resp, cap, out);
}

/* GET /v1/deploy/status — the background deploy's state plus `docker compose ps`.
 * Returns {enabled, running, last_exit|null, output, ps}. */
int rh_deploy_status(const route_req_t *rq, char *resp, int cap)
{
   (void)rq;
   int g = deploy_route_guard(resp, cap);
   if (g)
      return g;

   int running = 0, last_exit = 0;
   char out[8192];
   deploy_apply_state(&running, &last_exit, out, sizeof(out));

   char ps[8192];
   int ps_code = -1;
   (void)deploy_apply_status(ps, sizeof(ps), &ps_code);

   cJSON *o = cJSON_CreateObject();
   if (!o)
      return err_json(resp, cap, 500, "out of memory");
   cJSON_AddBoolToObject(o, "enabled", 1);
   cJSON_AddBoolToObject(o, "running", running);
   if (last_exit == INT_MIN)
      cJSON_AddNullToObject(o, "last_exit");
   else
      cJSON_AddNumberToObject(o, "last_exit", last_exit);
   cJSON_AddStringToObject(o, "output", out);
   cJSON_AddStringToObject(o, "ps", ps_code == 0 ? ps : "");
   char *s = cJSON_PrintUnformatted(o);
   int n = s ? snprintf(resp, (size_t)cap, "%s", s) : -1;
   free(s);
   cJSON_Delete(o);
   return (n > 0 && n < cap) ? 200 : err_json(resp, cap, 500, "response too large");
}

/* GET /v1/server/forensics — authenticated access to the shutdown records that
 * are otherwise only visible on the server filesystem. Keep this read-only:
 * startup owns stale-running-marker reconciliation. */
int rh_server_forensics(const route_req_t *rq, char *resp, int cap)
{
   (void)rq;
   shutdown_ctx_t rows[50];
   int count = shutdown_forensics_list_recent(rows, 50);
   if (count < 0)
      count = 0;

   cJSON *root = cJSON_CreateObject();
   cJSON *items = root ? cJSON_AddArrayToObject(root, "recent_shutdowns") : NULL;
   if (!root || !items)
   {
      cJSON_Delete(root);
      return err_json(resp, cap, 500, "out of memory");
   }
   for (int i = 0; i < count; i++)
   {
      cJSON *item = cJSON_CreateObject();
      if (!item)
         continue;
      cJSON_AddNumberToObject(item, "at", (double)rows[i].at);
      cJSON_AddStringToObject(item, "daemon", rows[i].daemon);
      cJSON_AddNumberToObject(item, "daemon_pid", rows[i].daemon_pid);
      cJSON_AddStringToObject(item, "signal", rows[i].signal_name);
      cJSON_AddNumberToObject(item, "signal_number", rows[i].signal_number);
      cJSON_AddNumberToObject(item, "sender_pid", rows[i].sender_pid);
      cJSON_AddStringToObject(item, "sender_comm", rows[i].sender_comm);
      cJSON_AddNumberToObject(item, "uptime_s", rows[i].uptime_s);
      cJSON_AddNumberToObject(item, "inflight_turns", rows[i].inflight_turns);
      cJSON_AddNumberToObject(item, "inflight_jobs", rows[i].inflight_jobs);
      cJSON_AddNumberToObject(item, "inflight_workers", rows[i].inflight_workers);
      cJSON_AddNumberToObject(item, "rss_kb", rows[i].rss_kb);
      cJSON_AddBoolToObject(item, "unclean_exit", rows[i].unclean_exit ? 1 : 0);
      cJSON_AddStringToObject(item, "process_tree", rows[i].process_tree);
      cJSON_AddItemToArray(items, item);
   }
   char *json = cJSON_PrintUnformatted(root);
   int n = json ? snprintf(resp, (size_t)cap, "%s", json) : -1;
   free(json);
   cJSON_Delete(root);
   return (n >= 0 && n < cap) ? 200 : err_json(resp, cap, 500, "response too large");
}

/* GET /v1/cli/manifest -- the method -> route map, read off the live registry.
 *
 * The thin client used to carry this map compiled in: 245 rows generated from
 * g_v1_routes by scripts/gen-cli-v1-routes.py, with a lint check diffing the
 * two. That kept the SOURCE TREE consistent with itself and could say nothing
 * about a deployed client against a deployed server, which is the only pairing
 * that exists at runtime. A client 324 commits behind its server could not
 * reach anything added in between and reported "has no /v1 route" --
 * indistinguishable from a typo. The static copy had also silently drifted: it
 * was missing workspace.mirror-sync, a route the server had all along.
 *
 * `op` is the method the client asks for. `async` marks rows whose POST returns
 * a run handle to poll rather than a final response -- the client must know
 * that to drive the request and cannot infer it from the path.
 *
 * RM_PREFIX rows are omitted: their path carries an inline {id} the client
 * substitutes, which is a different marshalling contract
 * (cli_v1_pathid_route_for_method). Rows with no `op` are not
 * method-addressable at all.
 */
/* POST /v1/commands/<group>.<verb> -- invoke a command from THE registry.
 *
 * Until this existed, aimee_command_register() had no consumer that could
 * actually CALL anything: neither aimee_command_find_method nor a command's own
 * handler had a production caller, so a registered command appeared in listings
 * and could not be invoked from any surface. That is worse than not appearing --
 * command_registry.h's whole point is that a listed capability is a reachable one.
 *
 * The body is the command's argument object, passed to its handler unchanged;
 * shaping it is the surface's job, not the handler's. */
static int emit_for_model_cli_error(const char *method_id, int http_status, const char *err_msg,
                                    char *resp, int cap)
{
   char group[96] = "";
   char verb[96] = "";
   if (method_id && method_id[0])
   {
      const char *dot = strchr(method_id, '.');
      if (dot)
      {
         size_t gl = (size_t)(dot - method_id);
         if (gl >= sizeof(group))
            gl = sizeof(group) - 1;
         memcpy(group, method_id, gl);
         group[gl] = '\0';
         snprintf(verb, sizeof(verb), "%s", dot + 1);
      }
      else
      {
         snprintf(group, sizeof(group), "%s", method_id);
      }
   }

   cJSON *commands = cli_command_defs_to_json();
   cJSON *dispatch = cli_dispatch_defs_to_json();
   cJSON *req = cJSON_CreateObject();
   int st = 502;
   cJSON *proj = (commands && dispatch && req)
                     ? server_native_tools_project(commands, dispatch, NULL, req,
                                                   aimee_command_registry_generation(),
                                                   server_capability_for_method, &st)
                     : NULL;
   cJSON *receipt = server_native_format_cli_error(
       group, verb, err_msg, proj ? cJSON_GetObjectItemCaseSensitive(proj, "commands") : NULL);
   cJSON_Delete(proj);
   cJSON_Delete(req);
   cJSON_Delete(dispatch);
   cJSON_Delete(commands);
   if (!receipt)
      return err_json(resp, cap, http_status, err_msg);
   char *wire = cJSON_PrintUnformatted(receipt);
   cJSON_Delete(receipt);
   if (!wire || (int)strlen(wire) >= cap)
   {
      free(wire);
      return err_json(resp, cap, http_status, err_msg);
   }
   snprintf(resp, (size_t)cap, "%s", wire);
   free(wire);
   return http_status;
}

static int is_positive_int_str(const char *s)
{
   if (!s || !s[0])
      return 0;
   for (const char *p = s; *p; p++)
   {
      if (*p < '0' || *p > '9')
         return 0;
   }
   return atoi(s) > 0;
}

/* Map CLI positional/flag `args` arrays (sent by aimee-native `aimee_cli`) onto
 * the named JSON fields expected by built-in `rh_dispatch_op` handlers. Existing
 * named fields on `req` always take precedence. */
static void normalize_builtin_command_args(const char *method, cJSON *req)
{
   if (!method || !req || !cJSON_IsObject(req))
      return;
   cJSON *jargs = cJSON_GetObjectItemCaseSensitive(req, "args");
   if (!cJSON_IsArray(jargs))
      return;

   const char *pos[32];
   int npos = 0;
   int n = cJSON_GetArraySize(jargs);
   for (int i = 0; i < n; i++)
   {
      cJSON *item = cJSON_GetArrayItem(jargs, i);
      if (!cJSON_IsString(item) || !item->valuestring)
         continue;
      const char *tok = item->valuestring;
      if (strcmp(tok, "--project") == 0 && i + 1 < n)
      {
         cJSON *v = cJSON_GetArrayItem(jargs, ++i);
         if (cJSON_IsString(v) && v->valuestring && v->valuestring[0] &&
             !cJSON_GetObjectItemCaseSensitive(req, "project"))
            cJSON_AddStringToObject(req, "project", v->valuestring);
         continue;
      }
      if (strcmp(tok, "--scope") == 0 && i + 1 < n)
      {
         cJSON *v = cJSON_GetArrayItem(jargs, ++i);
         if (cJSON_IsString(v) && v->valuestring && v->valuestring[0] &&
             !cJSON_GetObjectItemCaseSensitive(req, "scope"))
            cJSON_AddStringToObject(req, "scope", v->valuestring);
         continue;
      }
      if (strcmp(tok, "--cwd") == 0 && i + 1 < n)
      {
         cJSON *v = cJSON_GetArrayItem(jargs, ++i);
         if (cJSON_IsString(v) && v->valuestring && v->valuestring[0] &&
             !cJSON_GetObjectItemCaseSensitive(req, "cwd"))
            cJSON_AddStringToObject(req, "cwd", v->valuestring);
         continue;
      }
      if (strcmp(tok, "--json") == 0)
         continue;
      if (tok[0] == '-' && tok[1] == '-')
         continue;
      if (npos < 32)
         pos[npos++] = tok;
   }

   if (strcmp(method, "index.find") == 0)
   {
      if (npos >= 1 && !cJSON_GetObjectItemCaseSensitive(req, "identifier"))
         cJSON_AddStringToObject(req, "identifier", pos[0]);
   }
   else if (strcmp(method, "index.find_callers") == 0 || strcmp(method, "index.find_callees") == 0)
   {
      if (npos >= 1 && !cJSON_GetObjectItemCaseSensitive(req, "symbol"))
         cJSON_AddStringToObject(req, "symbol", pos[0]);
   }
   else if (strcmp(method, "index.structure") == 0 || strcmp(method, "index.blast_radius") == 0)
   {
      if (npos >= 2 && !cJSON_GetObjectItemCaseSensitive(req, "project") &&
          !cJSON_GetObjectItemCaseSensitive(req, "file_path"))
      {
         cJSON_AddStringToObject(req, "project", pos[0]);
         cJSON_AddStringToObject(req, "file_path", pos[1]);
      }
      else if (npos >= 1 && !cJSON_GetObjectItemCaseSensitive(req, "file_path"))
      {
         cJSON_AddStringToObject(req, "file_path", pos[0]);
      }
   }
   else if (strcmp(method, "index.span") == 0)
   {
      int fi = 0;
      if (npos >= 2 && !is_positive_int_str(pos[1]) &&
          !cJSON_GetObjectItemCaseSensitive(req, "project"))
      {
         cJSON_AddStringToObject(req, "project", pos[0]);
         fi = 1;
      }
      if (fi < npos && !cJSON_GetObjectItemCaseSensitive(req, "file_path"))
         cJSON_AddStringToObject(req, "file_path", pos[fi]);
      if (fi + 1 < npos && is_positive_int_str(pos[fi + 1]) &&
          !cJSON_GetObjectItemCaseSensitive(req, "line_start"))
         cJSON_AddNumberToObject(req, "line_start", atoi(pos[fi + 1]));
      if (fi + 2 < npos && is_positive_int_str(pos[fi + 2]) &&
          !cJSON_GetObjectItemCaseSensitive(req, "line_end"))
         cJSON_AddNumberToObject(req, "line_end", atoi(pos[fi + 2]));
   }
   else if (strcmp(method, "index.hybrid") == 0)
   {
      if (npos > 1 && !cJSON_GetObjectItemCaseSensitive(req, "queries"))
      {
         cJSON *arr = cJSON_AddArrayToObject(req, "queries");
         if (arr)
         {
            for (int i = 0; i < npos; i++)
               cJSON_AddItemToArray(arr, cJSON_CreateString(pos[i]));
         }
         cJSON_DeleteItemFromObjectCaseSensitive(req, "query");
      }
      else if (npos == 1 && !cJSON_GetObjectItemCaseSensitive(req, "query"))
      {
         cJSON_AddStringToObject(req, "query", pos[0]);
      }
   }
   else if (strcmp(method, "delegate.status") == 0)
   {
      if (npos == 1 && is_positive_int_str(pos[0]) &&
          !cJSON_GetObjectItemCaseSensitive(req, "job_id"))
      {
         cJSON_AddNumberToObject(req, "job_id", atoi(pos[0]));
      }
      else if (npos > 1 && !cJSON_GetObjectItemCaseSensitive(req, "job_ids"))
      {
         cJSON *arr = cJSON_AddArrayToObject(req, "job_ids");
         if (arr)
         {
            for (int i = 0; i < npos; i++)
            {
               if (is_positive_int_str(pos[i]))
                  cJSON_AddItemToArray(arr, cJSON_CreateNumber(atoi(pos[i])));
            }
         }
      }
   }
   else if (strcmp(method, "help.get") == 0)
   {
      if (!cJSON_GetObjectItemCaseSensitive(req, "arguments"))
      {
         cJSON *hargs = cJSON_AddObjectToObject(req, "arguments");
         if (hargs && npos > 0)
         {
            char topic[256] = "";
            size_t off = 0;
            for (int i = 0; i < npos && off + 2 < sizeof(topic); i++)
            {
               int w = snprintf(topic + off, sizeof(topic) - off, "%s%s", i ? " " : "", pos[i]);
               if (w > 0)
                  off += (size_t)w < sizeof(topic) - off ? (size_t)w : sizeof(topic) - off - 1;
            }
            cJSON_AddStringToObject(hargs, "topic", topic);
         }
      }
   }

   cJSON_DeleteItemFromObjectCaseSensitive(req, "args");
}

/* Match a short repo/project name (e.g. "aimee" or "project-zenogias") or a
 * remote client cwd (e.g. "/home/user/dev/aimee/.aimee/worktrees/<id>/main")
 * to a unique registered index project name (e.g. "rakuensoftware/aimee"). */
static int match_unique_index_project_json(const char *cand, const cJSON *projects, char *out,
                                           size_t out_cap)
{
   if (!cand || !cand[0] || !cJSON_IsArray(projects) || !out || out_cap == 0)
      return -1;
   /* 1. Exact project name match always wins. */
   const cJSON *item = NULL;
   cJSON_ArrayForEach(item, projects)
   {
      const cJSON *jn = cJSON_GetObjectItemCaseSensitive(item, "name");
      if (cJSON_IsString(jn) && jn->valuestring && strcmp(jn->valuestring, cand) == 0)
      {
         snprintf(out, out_cap, "%s", jn->valuestring);
         return 0;
      }
   }
   /* 2. Unique "/<cand>" repo-suffix match (case-insensitive). */
   size_t clen = strlen(cand);
   const char *matched_name = NULL;
   int matches = 0;
   cJSON_ArrayForEach(item, projects)
   {
      const cJSON *jn = cJSON_GetObjectItemCaseSensitive(item, "name");
      if (!cJSON_IsString(jn) || !jn->valuestring || !jn->valuestring[0])
         continue;
      const char *name = jn->valuestring;
      const char *slash = strrchr(name, '/');
      const char *repo = slash ? slash + 1 : name;
      if (strlen(repo) == clen && strcasecmp(repo, cand) == 0)
      {
         matched_name = name;
         matches++;
      }
   }
   if (matches == 1 && matched_name)
   {
      snprintf(out, out_cap, "%s", matched_name);
      return 0;
   }
   return -1;
}

static pthread_mutex_t g_index_projects_cache_mu = PTHREAD_MUTEX_INITIALIZER;
static cJSON *g_index_projects_cache = NULL;
static time_t g_index_projects_cache_at = 0;

static cJSON *get_cached_index_projects(void)
{
   time_t now = time(NULL);
   pthread_mutex_lock(&g_index_projects_cache_mu);
   if (g_index_projects_cache && now - g_index_projects_cache_at < 60)
   {
      cJSON *copy = cJSON_Duplicate(g_index_projects_cache, 1);
      pthread_mutex_unlock(&g_index_projects_cache_mu);
      return copy;
   }
   pthread_mutex_unlock(&g_index_projects_cache_mu);

   char *list_buf = malloc(SHTTP_RESP_MAX);
   if (!list_buf)
      return NULL;
   list_buf[0] = '\0';
   static const char list_req[] = "{\"method\":\"index.list\"}";
   int lrc = loopback_rpc(list_req, (int)(sizeof(list_req) - 1), list_buf, SHTTP_RESP_MAX,
                          g_rpc_conn_caps);
   cJSON *list_resp = (lrc >= 200 && lrc < 300 && list_buf[0]) ? cJSON_Parse(list_buf) : NULL;
   free(list_buf);
   cJSON *projects =
       list_resp ? cJSON_DetachItemFromObjectCaseSensitive(list_resp, "projects") : NULL;
   cJSON_Delete(list_resp);
   if (!cJSON_IsArray(projects) || cJSON_GetArraySize(projects) <= 0)
   {
      cJSON_Delete(projects);
      return NULL;
   }

   pthread_mutex_lock(&g_index_projects_cache_mu);
   cJSON_Delete(g_index_projects_cache);
   g_index_projects_cache = cJSON_Duplicate(projects, 1);
   g_index_projects_cache_at = time(NULL);
   pthread_mutex_unlock(&g_index_projects_cache_mu);
   return projects;
}

static void resolve_builtin_index_project(cJSON *req)
{
   if (!req || !cJSON_IsObject(req))
      return;
   const cJSON *jproj = cJSON_GetObjectItemCaseSensitive(req, "project");
   const cJSON *jcwd = cJSON_GetObjectItemCaseSensitive(req, "cwd");
   const char *proj = (cJSON_IsString(jproj) && jproj->valuestring) ? jproj->valuestring : "";
   const char *cwd = (cJSON_IsString(jcwd) && jcwd->valuestring) ? jcwd->valuestring : "";
   if (!proj[0] && !cwd[0])
      return;

   cJSON *projects = get_cached_index_projects();
   if (!projects)
      return;

   char resolved[MAX_PATH_LEN] = "";
   if (proj[0] && match_unique_index_project_json(proj, projects, resolved, sizeof(resolved)) == 0)
   {
      if (strcmp(proj, resolved) != 0)
         cJSON_ReplaceItemInObjectCaseSensitive(req, "project", cJSON_CreateString(resolved));
      cJSON_Delete(projects);
      return;
   }

   /* Walk cwd components from leaf to root so worktree paths like
    * /home/user/dev/aimee/.aimee/worktrees/<id>/main match "rakuensoftware/aimee". */
   if (cwd[0])
   {
      char pathbuf[MAX_PATH_LEN];
      snprintf(pathbuf, sizeof(pathbuf), "%s", cwd);
      /* Strip "/.aimee/worktrees/..." if present so the repo directory is the leaf. */
      char *wt = strstr(pathbuf, "/.aimee/worktrees/");
      if (wt)
         *wt = '\0';
      size_t plen = strlen(pathbuf);
      while (plen > 1 && pathbuf[plen - 1] == '/')
         pathbuf[--plen] = '\0';
      while (plen > 0)
      {
         char *slash = strrchr(pathbuf, '/');
         const char *seg = slash ? slash + 1 : pathbuf;
         if (seg[0] &&
             match_unique_index_project_json(seg, projects, resolved, sizeof(resolved)) == 0)
         {
            cJSON_DeleteItemFromObjectCaseSensitive(req, "project");
            cJSON_AddStringToObject(req, "project", resolved);
            cJSON_Delete(projects);
            return;
         }
         if (!slash)
            break;
         *slash = '\0';
         plen = (size_t)(slash - pathbuf);
      }
   }
   cJSON_Delete(projects);
}

/* Fallback for built-in synchronous dispatch-backed commands (`g_v1_routes` rows
 * routed via `rh_dispatch_op`, such as `index.find`, `index.structure`, `index.span`,
 * `index.hybrid`, `index.find_callers`, `index.blast_radius`, `delegate.status`,
 * `help.get`). Returns HTTP status >= 200 when handled, or -1 if not a built-in op. */
static int invoke_builtin_command(const char *method, const cJSON *args, int for_model,
                                  int max_result_tokens, char *resp, int cap)
{
   const http_route_t *matched = NULL;
   for (int i = 0; g_v1_routes[i].verb; i++)
   {
      const http_route_t *e = &g_v1_routes[i];
      if (e->kind == RM_EXACT && e->handler == rh_dispatch_op && e->op &&
          strcmp(e->op, method) == 0)
      {
         matched = e;
         break;
      }
   }
   if (!matched)
      return -1;

   uint32_t need = matched->caps ? matched->caps : server_capability_for_method(method);
   if (need && (g_rpc_conn_caps & need) != need)
      return for_model ? emit_for_model_cli_error(method, 403, "forbidden", resp, cap)
                       : err_json(resp, cap, 403, "forbidden");

   cJSON *req = (args && cJSON_IsObject(args)) ? cJSON_Duplicate(args, 1) : cJSON_CreateObject();
   if (!req)
      return err_json(resp, cap, 500, "out of memory");
   normalize_builtin_command_args(method, req);
   if (strncmp(method, "index.", 6) == 0)
      resolve_builtin_index_project(req);
   cJSON_DeleteItemFromObjectCaseSensitive(req, "method");
   cJSON_AddStringToObject(req, "method", method);

   char *line = cJSON_PrintUnformatted(req);
   cJSON_Delete(req);
   if (!line)
      return err_json(resp, cap, 500, "out of memory");

   char *rpc_buf = malloc(SHTTP_RESP_MAX);
   if (!rpc_buf)
   {
      free(line);
      return err_json(resp, cap, 500, "out of memory");
   }
   rpc_buf[0] = '\0';
   int rc = loopback_rpc(line, (int)strlen(line), rpc_buf, SHTTP_RESP_MAX, g_rpc_conn_caps);
   free(line);

   cJSON *parsed = rpc_buf[0] ? cJSON_Parse(rpc_buf) : NULL;
   free(rpc_buf);
   if (!parsed)
      return for_model
                 ? emit_for_model_cli_error(method, rc >= 400 ? rc : 502,
                                            "built-in command returned invalid response", resp, cap)
                 : err_json(resp, cap, rc >= 400 ? rc : 502,
                            "built-in command returned invalid response");

   const cJSON *jst = cJSON_GetObjectItemCaseSensitive(parsed, "status");
   int is_err = (rc >= 400) || (cJSON_IsString(jst) && strcmp(jst->valuestring, "error") == 0);
   if (is_err)
   {
      const cJSON *jmsg = cJSON_GetObjectItemCaseSensitive(parsed, "message");
      if (!cJSON_IsString(jmsg))
         jmsg = cJSON_GetObjectItemCaseSensitive(parsed, "error");
      const char *msg = (cJSON_IsString(jmsg) && jmsg->valuestring && jmsg->valuestring[0])
                            ? jmsg->valuestring
                            : "built-in command failed";
      int st = rc >= 400 ? rc : 400;
      int out_rc = for_model ? emit_for_model_cli_error(method, st, msg, resp, cap)
                             : err_json(resp, cap, st, msg);
      cJSON_Delete(parsed);
      return out_rc;
   }

   int truncated = 0;
   if (for_model)
   {
      cJSON *shaped = server_native_shape_tool_output(parsed, max_result_tokens, &truncated);
      cJSON_Delete(parsed);
      parsed = shaped;
      if (!parsed)
         return err_json(resp, cap, 500, "out of memory");
   }

   cJSON *root = cJSON_CreateObject();
   if (!root)
   {
      cJSON_Delete(parsed);
      return err_json(resp, cap, 500, "out of memory");
   }
   cJSON_AddStringToObject(root, "status", "ok");
   if (for_model)
      cJSON_AddBoolToObject(root, "truncated", truncated);
   cJSON_AddItemToObject(root, "result", parsed);
   return emit(resp, cap, root);
}

int rh_command_invoke(const route_req_t *rq, char *resp, int cap)
{
   if (!rq->id || !rq->id[0])
      return err_json(resp, cap, 400, "missing command method");

   cJSON *args = NULL;
   int for_model = 0;
   int max_result_tokens = AIMEE_NATIVE_RESULT_DEFAULT_MAX_TOKENS;
   if (rq->body && rq->body_len > 0)
   {
      args = cJSON_ParseWithLength(rq->body, (size_t)rq->body_len);
      if (!args)
         return err_json(resp, cap, 400, "invalid JSON body");
      if (cJSON_IsObject(args))
      {
         cJSON *jfm = cJSON_GetObjectItemCaseSensitive(args, "for_model");
         if (cJSON_IsTrue(jfm))
            for_model = 1;
         cJSON *jmt = cJSON_GetObjectItemCaseSensitive(args, "max_result_tokens");
         if (cJSON_IsNumber(jmt) && jmt->valuedouble >= 16.0 && jmt->valuedouble <= 8192.0)
            max_result_tokens = (int)jmt->valuedouble;
         cJSON_DeleteItemFromObjectCaseSensitive(args, "for_model");
         cJSON_DeleteItemFromObjectCaseSensitive(args, "max_result_tokens");
      }
   }

   /* A plugin instance may have attached since the last refresh; converge before
    * deciding a command does not exist. */
   aimee_module_commands_refresh(2000);

   const aimee_command_t *cmd = aimee_command_find_method(rq->id);
   if (!cmd || !cmd->fn)
   {
      int builtin_rc =
          invoke_builtin_command(rq->id, args, for_model, max_result_tokens, resp, cap);
      cJSON_Delete(args);
      if (builtin_rc >= 0)
         return builtin_rc;
      return for_model ? emit_for_model_cli_error(rq->id, 404, "no such command", resp, cap)
                       : err_json(resp, cap, 404, "no such command");
   }
   if (!(cmd->surfaces & AIMEE_SURFACE_RPC))
   {
      cJSON_Delete(args);
      return for_model ? emit_for_model_cli_error(rq->id, 404, "command is not on the RPC surface",
                                                  resp, cap)
                       : err_json(resp, cap, 404, "command is not on the RPC surface");
   }

   const char *account = server_request_account();
   const char *principal = request_context_principal();
   if (!account)
      account = "";
   cJSON *context = cJSON_CreateObject();
   if (!context)
   {
      cJSON_Delete(args);
      return err_json(resp, cap, 500, "out of memory");
   }
   cJSON_AddBoolToObject(context, "authenticated", account[0] || principal[0]);
   cJSON_AddBoolToObject(context, "user_authority", account[0] != 0);
   cJSON_AddStringToObject(context, "principal", account[0] ? account : principal);
   cJSON_AddStringToObject(context, "transport_identity", principal);
   cJSON *result = NULL;
   int dispatched = aimee_module_commands_dispatch_raw_context(rq->id, args, context, &result);
   cJSON_Delete(context);
   if (!dispatched)
      result = cmd->fn(args, cmd->ud);
   cJSON_Delete(args);
   if (!result)
      return for_model ? emit_for_model_cli_error(rq->id, 502, "command handler failed", resp, cap)
                       : err_json(resp, cap, 502, "command handler failed");

   int truncated = 0;
   if (for_model)
   {
      cJSON *shaped = server_native_shape_tool_output(result, max_result_tokens, &truncated);
      cJSON_Delete(result);
      result = shaped;
      if (!result)
         return err_json(resp, cap, 500, "out of memory");
   }

   cJSON *root = cJSON_CreateObject();
   if (!root)
   {
      cJSON_Delete(result);
      return err_json(resp, cap, 500, "out of memory");
   }
   cJSON_AddStringToObject(root, "status", "ok");
   if (for_model)
      cJSON_AddBoolToObject(root, "truncated", truncated);
   cJSON_AddItemToObject(root, "result", result);
   return emit(resp, cap, root);
}

int rh_cli_manifest(const route_req_t *rq, char *resp, int cap)
{
   (void)rq;
   cJSON *root = cJSON_CreateObject();
   cJSON *routes = cJSON_CreateArray();
   if (!root || !routes)
   {
      cJSON_Delete(root);
      cJSON_Delete(routes);
      return err_json(resp, cap, 500, "out of memory");
   }
   for (int i = 0; g_v1_routes[i].verb; i++)
   {
      const http_route_t *e = &g_v1_routes[i];
      if (!e->op || !e->op[0] || e->kind != RM_EXACT)
         continue;
      if (e->handler != rh_dispatch_op && e->handler != rh_dispatch_op_async)
         continue;
      cJSON *row = cJSON_CreateObject();
      if (!row)
         continue;
      cJSON_AddStringToObject(row, "op", e->op);
      cJSON_AddStringToObject(row, "verb", e->verb);
      cJSON_AddStringToObject(row, "path", e->path);
      if (e->handler == rh_dispatch_op_async)
         cJSON_AddBoolToObject(row, "async", 1);
      cJSON_AddItemToArray(routes, row);
   }
   /* Commands a MODULE declared, which no compiled route table can know.
    *
    * A plugin module hosts one MCP server or pluggy plugin and declares its
    * tools over the bus; those commands exist only while that instance is
    * attached, so they cannot come from g_v1_routes. Refreshing here rather
    * than at boot is what lets an instance that started after the daemon show
    * up without a restart -- the TTL keeps that from costing a bus round trip
    * per attached instance on every request.
    *
    * They are added to the SAME `routes` array on purpose: a client already
    * knows how to read it, and the whole point of the command registry is that
    * one declaration reaches every surface. A dynamic row that collides with a
    * static one is skipped, so a plugin can never shadow a built-in route. */
   aimee_module_commands_refresh(2000);
   for (size_t i = 0; i < aimee_command_count(); i++)
   {
      const aimee_command_t *c = aimee_command_at(i);
      if (!c || !(c->surfaces & AIMEE_SURFACE_RPC))
         continue;
      char op[192];
      snprintf(op, sizeof op, "%s.%s", c->group, c->verb);
      int shadowed = 0;
      cJSON *existing = NULL;
      cJSON_ArrayForEach(existing, routes)
      {
         const cJSON *existing_op = cJSON_GetObjectItemCaseSensitive(existing, "op");
         if (cJSON_IsString(existing_op) && strcmp(existing_op->valuestring, op) == 0)
         {
            shadowed = 1;
            break;
         }
      }
      if (shadowed)
         continue;
      cJSON *row = cJSON_CreateObject();
      if (!row)
         continue;
      cJSON_AddStringToObject(row, "op", op);
      cJSON_AddStringToObject(row, "verb", "POST");
      /* The FULL path, not the prefix. An earlier draft advertised the bare
       * "/v1/commands/" here, which is a route no client can reach -- exactly
       * the "listed but unroutable" failure the registry exists to remove. */
      char path[224];
      snprintf(path, sizeof path, "/v1/commands/%s", op);
      cJSON_AddStringToObject(row, "path", path);
      cJSON_AddBoolToObject(row, "module", 1);
      if (c->summary && c->summary[0])
         cJSON_AddStringToObject(row, "summary", c->summary);
      cJSON_AddItemToArray(routes, row);
   }

   /* Bumped only when the SHAPE of this document changes. A client that does
    * not recognise the version must say so rather than guess at the rows. */
   cJSON_AddNumberToObject(root, "manifest_version", 1);
   cJSON_AddStringToObject(root, "server_version", AIMEE_VERSION);
   cJSON_AddItemToObject(root, "routes", routes);
   /* The catalogue a human is shown. `routes` says how to ADDRESS a method;
    * this says what exists and what it is for. Both answer "what can I do?",
    * so both ride one document and one round trip. Absent rather than empty if
    * it cannot be built: a client that gets no catalogue falls back to its
    * bootstrap list and says so, which beats rendering an empty command list as
    * though the server had none. */
   cJSON *commands = cli_command_defs_to_json();
   if (commands)
      cJSON_AddItemToObject(root, "commands", commands);
   /* How the words a user types become a method. `routes` says how to ADDRESS a
    * method and `commands` says what exists; without this the client can render
    * a new command in help and still not be able to invoke it. */
   cJSON *dispatch = cli_dispatch_defs_to_json();
   if (dispatch)
      cJSON_AddItemToObject(root, "dispatch", dispatch);
   /* The last link: a client that knows a command exists, how to address it and
    * how to reach it still refuses to send anything unless it knows what body
    * to build. "Takes no arguments" is the part of that which is pure data;
    * the argument specs are the part that describes how words become fields.
    * Both are `marshal` rows — one list, distinguished by whether `args` is
    * the string "none" or an object — so a client reads one thing rather than
    * learning where to look for each kind. */
   cJSON *marshal = cli_marshal_defs_to_json();
   if (marshal)
   {
      cJSON *specs = cli_argspec_defs_to_json();
      /* Detached one at a time rather than moved wholesale: cJSON has no
       * splice, and re-parenting the array's children by hand is how lists get
       * silently truncated. */
      while (specs && cJSON_GetArraySize(specs) > 0)
         cJSON_AddItemToArray(marshal, cJSON_DetachItemFromArray(specs, 0));
      cJSON_Delete(specs);
      cJSON_AddItemToObject(root, "marshal", marshal);
   }

   char *s = cJSON_PrintUnformatted(root);
   int n = s ? snprintf(resp, (size_t)cap, "%s", s) : -1;
   free(s);
   cJSON_Delete(root);
   if (n <= 0 || n >= cap)
      return err_json(resp, cap, 500, "cli manifest too large");
   return 200;
}

/* POST /v1/native/tools -- export a 16k-budgeted, CLI-surface Native Tool Bank
 * for aimee-native model plugins (Radiance + vLLM). No MCP dependency: derives
 * directly from cli_command_defs, cli_dispatch_defs, command_registry.h, and
 * server_capability_for_method(). */
int rh_native_tools(const route_req_t *rq, char *resp, int cap)
{
   cJSON *body = rq->body ? cJSON_Parse(rq->body) : NULL;
   if (!cJSON_IsObject(body))
   {
      cJSON_Delete(body);
      return err_json(resp, cap, 400, "native tools requires a JSON object");
   }

   aimee_module_commands_refresh(2000);
   cJSON *commands = cli_command_defs_to_json();
   cJSON *dispatch = cli_dispatch_defs_to_json();
   cJSON *reg_cmds = cJSON_CreateArray();
   if (reg_cmds)
   {
      for (size_t i = 0; i < aimee_command_count(); i++)
      {
         const aimee_command_t *c = aimee_command_at(i);
         if (!c || !(c->surfaces & AIMEE_SURFACE_CLI))
            continue;
         cJSON *row = cJSON_CreateObject();
         if (!row)
            continue;
         cJSON_AddStringToObject(row, "group", c->group ? c->group : "");
         cJSON_AddStringToObject(row, "verb", c->verb ? c->verb : "");
         if (c->summary && c->summary[0])
            cJSON_AddStringToObject(row, "summary", c->summary);
         cJSON_AddItemToArray(reg_cmds, row);
      }
   }

   int status = 502;
   cJSON *out = server_native_tools_project(commands, dispatch, reg_cmds, body,
                                            aimee_command_registry_generation(),
                                            server_capability_for_method, &status);
   cJSON_Delete(body);
   cJSON_Delete(commands);
   cJSON_Delete(dispatch);
   cJSON_Delete(reg_cmds);

   if (!out)
      return err_json(resp, cap, status == 400 ? 400 : 502,
                      status == 400 ? "invalid native tools request" : "native tools unavailable");

   char *wire = cJSON_PrintUnformatted(out);
   cJSON_Delete(out);
   if (!wire || (int)strlen(wire) >= cap)
   {
      free(wire);
      return err_json(resp, cap, 502, "native tools response too large");
   }
   snprintf(resp, (size_t)cap, "%s", wire);
   free(wire);
   return 200;
}

/* Client pairing is independent of model deployment and works without a Docker
 * socket. A browser identity is required; the DB additionally enforces owner. */
int rh_clients(const route_req_t *rq, char *resp, int cap)
{
   const char *principal = server_http_identity_principal();
   if (!principal || strncmp(principal, "webuser:", 8) != 0)
      return err_json(resp, cap, 403, "client management requires the signed-in server owner");
   cJSON *body = rq->body && rq->body[0] ? cJSON_Parse(rq->body) : NULL;
   const char *action = strcmp(rq->method, "GET") == 0                ? "list"
                        : strcmp(rq->path, "/v1/clients/revoke") == 0 ? "revoke"
                                                                      : "create";
   cJSON *name = body ? cJSON_GetObjectItemCaseSensitive(body, "name") : NULL;
   cJSON *id = body ? cJSON_GetObjectItemCaseSensitive(body, "id") : NULL;
   if ((strcmp(action, "create") == 0 && !cJSON_IsString(name)) ||
       (strcmp(action, "revoke") == 0 && !cJSON_IsString(id)))
   {
      cJSON_Delete(body);
      return err_json(resp, cap, 400, "a client name or ID is required");
   }
   int status =
       server_http_clients_manage(principal, action, cJSON_IsString(id) ? id->valuestring : "",
                                  cJSON_IsString(name) ? name->valuestring : "", resp, (size_t)cap);
   cJSON_Delete(body);
   if (status == 503)
      return err_json(resp, cap, 503, "client authorization store unavailable");
   if (status == 403)
      return err_json(resp, cap, 403, "only the server owner can manage clients");
   if (status == 400)
      return err_json(resp, cap, 400, "invalid client name or ID");
   if (status == 404)
      return err_json(resp, cap, 404, "client not found");
   return status;
}
