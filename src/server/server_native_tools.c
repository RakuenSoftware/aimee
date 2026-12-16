#include "server_native_tools.h"
#include "aimee_sha256.h"
#include "server.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int estimate_tokens_bytes(size_t bytes)
{
   return (int)((bytes + 3u) / 4u);
}

static int is_explicit_read_method(const char *method)
{
   if (!method || !method[0])
      return 0;
   return strcmp(method, "server.health") == 0 || strcmp(method, "server.info") == 0;
}

const char *server_native_tools_classify_execution(const char *method, const char *server_method,
                                                   server_native_tools_cap_fn cap_fn)
{
   if (!method || !method[0])
      return "passthrough";
   if (server_method && server_method[0])
   {
      if (strcmp(server_method, "mcp.call") == 0 || strcmp(server_method, "tool.execute") == 0 ||
          strcmp(server_method, "tool.call") == 0)
         return "passthrough";
   }
   if (is_explicit_read_method(method))
      return "runtime_read";
   if (!cap_fn)
      return "passthrough";

   const char *effective = (server_method && server_method[0]) ? server_method : method;
   uint32_t caps = cap_fn(effective);
   if (caps != 0 && (caps & ~CAPS_READ_ONLY) == 0)
      return "runtime_read";
   return "passthrough";
}

static const cJSON *find_command_meta(const cJSON *cli_commands, const char *group)
{
   if (!cJSON_IsArray(cli_commands) || !group || !group[0])
      return NULL;
   const cJSON *item = NULL;
   cJSON_ArrayForEach(item, cli_commands)
   {
      const cJSON *name = cJSON_GetObjectItemCaseSensitive(item, "name");
      if (cJSON_IsString(name) && name->valuestring && strcmp(name->valuestring, group) == 0)
         return item;
   }
   return NULL;
}

/* Extract the one-line description for `verb` from a command group's
 * newline-delimited `subcommands` help block (e.g. "  search   Search stored memory\n").
 * Falls back to the group's top-level summary when no subcommand line matches. */
static void extract_summary(const cJSON *meta, const char *verb, char *out, size_t out_cap)
{
   out[0] = '\0';
   if (!meta || out_cap == 0)
      return;

   if (verb && verb[0])
   {
      const cJSON *subs = cJSON_GetObjectItemCaseSensitive(meta, "subcommands");
      if (cJSON_IsString(subs) && subs->valuestring)
      {
         size_t vlen = strlen(verb);
         const char *p = subs->valuestring;
         while (*p)
         {
            const char *eol = strchr(p, '\n');
            size_t line_len = eol ? (size_t)(eol - p) : strlen(p);
            const char *s = p;
            while (s < p + line_len && (*s == ' ' || *s == '\t'))
               s++;
            if ((size_t)(p + line_len - s) >= vlen && strncmp(s, verb, vlen) == 0 &&
                (s + vlen == p + line_len || s[vlen] == ' ' || s[vlen] == '\t'))
            {
               const char *d = s + vlen;
               /* Skip optional placeholder args like "<id>" or "[opt]" until a
                * double-space separator or end of line. */
               const char *sep = strstr(d, "  ");
               if (sep && sep < p + line_len)
               {
                  d = sep;
                  while (d < p + line_len && (*d == ' ' || *d == '\t'))
                     d++;
               }
               else
               {
                  while (d < p + line_len && (*d == ' ' || *d == '\t'))
                     d++;
               }
               size_t dlen = (size_t)(p + line_len - d);
               while (dlen > 0 && (d[dlen - 1] == ' ' || d[dlen - 1] == '\t' || d[dlen - 1] == '\r'))
                  dlen--;
               if (dlen > 0)
               {
                  if (dlen >= out_cap)
                     dlen = out_cap - 1;
                  memcpy(out, d, dlen);
                  out[dlen] = '\0';
                  return;
               }
            }
            if (!eol)
               break;
            p = eol + 1;
         }
      }
   }

   const cJSON *summary = cJSON_GetObjectItemCaseSensitive(meta, "summary");
   if (cJSON_IsString(summary) && summary->valuestring)
      snprintf(out, out_cap, "%s", summary->valuestring);
}

static int group_allowed(const cJSON *groups_filter, const char *group)
{
   if (!groups_filter)
      return 1;
   const cJSON *g = NULL;
   cJSON_ArrayForEach(g, groups_filter)
   {
      if (cJSON_IsString(g) && g->valuestring && strcmp(g->valuestring, group) == 0)
         return 1;
   }
   return 0;
}

static int tier_allowed(const char *entry_tier, int include_all)
{
   if (!entry_tier || !entry_tier[0])
      return 1;
   if (strcmp(entry_tier, "admin") == 0)
      return 0;
   if (strcmp(entry_tier, "core") == 0)
      return 1;
   if (include_all && strcmp(entry_tier, "advanced") == 0)
      return 1;
   return 0;
}

/* Append a candidate command entry into `all_entries`, deduplicating exact
 * matches on (group, verb) and returning -1 on conflicting method/execution. */
static int append_checked_entry(cJSON *all_entries, const char *group, const char *verb,
                                const char *method, const char *summary, const char *tier,
                                const char *execution)
{
   if (!group || !group[0] || !method || !method[0] || !execution || !execution[0])
      return -1;
   const char *v = verb ? verb : "";

   const cJSON *existing = NULL;
   cJSON_ArrayForEach(existing, all_entries)
   {
      const cJSON *eg = cJSON_GetObjectItemCaseSensitive(existing, "group");
      const cJSON *ev = cJSON_GetObjectItemCaseSensitive(existing, "verb");
      if (cJSON_IsString(eg) && cJSON_IsString(ev) && strcmp(eg->valuestring, group) == 0 &&
          strcmp(ev->valuestring, v) == 0)
      {
         const cJSON *em = cJSON_GetObjectItemCaseSensitive(existing, "method");
         const cJSON *ee = cJSON_GetObjectItemCaseSensitive(existing, "execution");
         int conflict = !cJSON_IsString(em) || strcmp(em->valuestring, method) != 0 ||
                        !cJSON_IsString(ee) || strcmp(ee->valuestring, execution) != 0;
         return conflict ? -1 : 0;
      }
   }

   char cmd[256];
   int n = v[0] ? snprintf(cmd, sizeof(cmd), "aimee %s %s", group, v)
                : snprintf(cmd, sizeof(cmd), "aimee %s", group);
   if (n <= 0 || (size_t)n >= sizeof(cmd))
      return -1;

   cJSON *row = cJSON_CreateObject();
   if (!row)
      return -1;
   if (!cJSON_AddStringToObject(row, "cmd", cmd) || !cJSON_AddStringToObject(row, "group", group) ||
       !cJSON_AddStringToObject(row, "verb", v) ||
       !cJSON_AddStringToObject(row, "method", method) ||
       !cJSON_AddStringToObject(row, "summary", summary ? summary : "") ||
       !cJSON_AddStringToObject(row, "tier", (tier && tier[0]) ? tier : "core") ||
       !cJSON_AddStringToObject(row, "execution", execution) ||
       !cJSON_AddItemToArray(all_entries, row))
   {
      cJSON_Delete(row);
      return -1;
   }
   return 0;
}

cJSON *server_native_tools_project(const cJSON *cli_commands, const cJSON *cli_dispatch,
                                   const cJSON *registry_commands, const cJSON *req,
                                   unsigned long generation, server_native_tools_cap_fn cap_fn,
                                   int *http_status_out)
{
   if (http_status_out)
      *http_status_out = 502;

   if (!cJSON_IsObject(req))
   {
      if (http_status_out)
         *http_status_out = 400;
      return NULL;
   }

   int include_all = 0;
   const cJSON *jtier = cJSON_GetObjectItemCaseSensitive(req, "tier");
   if (jtier)
   {
      if (!cJSON_IsString(jtier) || !jtier->valuestring)
      {
         if (http_status_out)
            *http_status_out = 400;
         return NULL;
      }
      if (strcmp(jtier->valuestring, "core") == 0)
         include_all = 0;
      else if (strcmp(jtier->valuestring, "all") == 0)
         include_all = 1;
      else
      {
         if (http_status_out)
            *http_status_out = 400;
         return NULL;
      }
   }

   const cJSON *jgroups = cJSON_GetObjectItemCaseSensitive(req, "groups");
   if (jgroups)
   {
      if (!cJSON_IsArray(jgroups))
      {
         if (http_status_out)
            *http_status_out = 400;
         return NULL;
      }
      const cJSON *g = NULL;
      cJSON_ArrayForEach(g, jgroups)
      {
         if (!cJSON_IsString(g) || !g->valuestring || !g->valuestring[0])
         {
            if (http_status_out)
               *http_status_out = 400;
            return NULL;
         }
      }
   }

   int limit_tokens = AIMEE_NATIVE_TOOLS_DEFAULT_TOKENS;
   const cJSON *jlimit = cJSON_GetObjectItemCaseSensitive(req, "limit_tokens");
   if (jlimit)
   {
      if (!cJSON_IsNumber(jlimit) || jlimit->valuedouble < 1.0 ||
          jlimit->valuedouble > (double)AIMEE_NATIVE_TOOLS_MAX_TOKENS)
      {
         if (http_status_out)
            *http_status_out = 400;
         return NULL;
      }
      limit_tokens = (int)jlimit->valuedouble;
   }

   int include_passthrough = 1;
   const cJSON *jpt = cJSON_GetObjectItemCaseSensitive(req, "include_passthrough");
   if (jpt)
   {
      if (!cJSON_IsBool(jpt))
      {
         if (http_status_out)
            *http_status_out = 400;
         return NULL;
      }
      include_passthrough = cJSON_IsTrue(jpt) ? 1 : 0;
   }

   if (!cJSON_IsArray(cli_dispatch))
   {
      if (http_status_out)
         *http_status_out = 502;
      return NULL;
   }

   cJSON *all_entries = cJSON_CreateArray();
   if (!all_entries)
      return NULL;

   /* 1. Project static CLI dispatch rows joined with cli_command_defs metadata. */
   const cJSON *d = NULL;
   cJSON_ArrayForEach(d, cli_dispatch)
   {
      if (!cJSON_IsObject(d))
         goto fail_source;
      const cJSON *jcmd = cJSON_GetObjectItemCaseSensitive(d, "cmd");
      const cJSON *jsub = cJSON_GetObjectItemCaseSensitive(d, "sub");
      const cJSON *jmethod = cJSON_GetObjectItemCaseSensitive(d, "method");
      const cJSON *jsmethod = cJSON_GetObjectItemCaseSensitive(d, "server_method");
      if (!cJSON_IsString(jcmd) || !jcmd->valuestring || !jcmd->valuestring[0] ||
          !cJSON_IsString(jmethod) || !jmethod->valuestring || !jmethod->valuestring[0])
         goto fail_source;

      const char *group = jcmd->valuestring;
      const char *verb = (cJSON_IsString(jsub) && jsub->valuestring) ? jsub->valuestring : "";
      const char *method = jmethod->valuestring;
      const char *smethod =
          (cJSON_IsString(jsmethod) && jsmethod->valuestring) ? jsmethod->valuestring : NULL;

      if (!group_allowed(jgroups, group))
         continue;

      const cJSON *meta = find_command_meta(cli_commands, group);
      const char *tier = "core";
      int hidden = 0;
      if (meta)
      {
         const cJSON *mt = cJSON_GetObjectItemCaseSensitive(meta, "tier");
         if (cJSON_IsString(mt) && mt->valuestring)
            tier = mt->valuestring;
         hidden = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(meta, "hidden_default")) ? 1 : 0;
      }
      if (hidden && !include_all && !jgroups)
         continue;
      if (!tier_allowed(tier, include_all))
         continue;

      const char *exec_mode = server_native_tools_classify_execution(method, smethod, cap_fn);
      if (!include_passthrough && strcmp(exec_mode, "passthrough") == 0)
         continue;

      char summary[160];
      extract_summary(meta, verb, summary, sizeof(summary));

      if (append_checked_entry(all_entries, group, verb, method, summary, tier, exec_mode) != 0)
         goto fail_source;
   }

   /* 2. Merge optional dynamic CLI commands from command_registry.h. */
   if (registry_commands)
   {
      if (!cJSON_IsArray(registry_commands))
         goto fail_source;
      const cJSON *r = NULL;
      cJSON_ArrayForEach(r, registry_commands)
      {
         if (!cJSON_IsObject(r))
            goto fail_source;
         const cJSON *jg = cJSON_GetObjectItemCaseSensitive(r, "group");
         const cJSON *jv = cJSON_GetObjectItemCaseSensitive(r, "verb");
         const cJSON *js = cJSON_GetObjectItemCaseSensitive(r, "summary");
         if (!cJSON_IsString(jg) || !jg->valuestring || !jg->valuestring[0] || !cJSON_IsString(jv) ||
             !jv->valuestring)
            goto fail_source;
         if (!group_allowed(jgroups, jg->valuestring))
            continue;

         char method[192];
         int mn = jv->valuestring[0]
                      ? snprintf(method, sizeof(method), "%s.%s", jg->valuestring, jv->valuestring)
                      : snprintf(method, sizeof(method), "%s", jg->valuestring);
         if (mn <= 0 || (size_t)mn >= sizeof(method))
            goto fail_source;

         const char *exec_mode = server_native_tools_classify_execution(method, NULL, cap_fn);
         if (!include_passthrough && strcmp(exec_mode, "passthrough") == 0)
            continue;
         const char *summary = (cJSON_IsString(js) && js->valuestring) ? js->valuestring : "";
         if (append_checked_entry(all_entries, jg->valuestring, jv->valuestring, method, summary,
                                  "core", exec_mode) != 0)
            goto fail_source;
      }
   }

   /* 3. Enforce the hard token budget strictly after full conflict validation. */
   cJSON *bounded = cJSON_CreateArray();
   if (!bounded)
      goto fail_source;

   size_t used_bytes = 2; /* "[]" */
   int truncated = 0;
   const cJSON *entry = NULL;
   cJSON_ArrayForEach(entry, all_entries)
   {
      char *rendered = cJSON_PrintUnformatted(entry);
      if (!rendered)
      {
         cJSON_Delete(bounded);
         goto fail_source;
      }
      size_t rlen = strlen(rendered);
      free(rendered);

      size_t extra = (cJSON_GetArraySize(bounded) > 0 ? 1u : 0u) + rlen;
      if (estimate_tokens_bytes(used_bytes + extra) > limit_tokens)
      {
         truncated = 1;
         break;
      }
      cJSON *copy = cJSON_Duplicate(entry, 1);
      if (!copy || !cJSON_AddItemToArray(bounded, copy))
      {
         cJSON_Delete(copy);
         cJSON_Delete(bounded);
         goto fail_source;
      }
      used_bytes += extra;
   }
   cJSON_Delete(all_entries);
   all_entries = NULL;

   /* 4. Compute deterministic SHA-256 digest over (generation + canonical commands JSON). */
   char *cmds_wire = cJSON_PrintUnformatted(bounded);
   if (!cmds_wire)
   {
      cJSON_Delete(bounded);
      return NULL;
   }
   size_t cmds_len = strlen(cmds_wire);
   size_t dig_cap = cmds_len + 64;
   char *dig_input = malloc(dig_cap);
   if (!dig_input)
   {
      free(cmds_wire);
      cJSON_Delete(bounded);
      return NULL;
   }
   int dig_n = snprintf(dig_input, dig_cap, "v1:cli:%lu:%s", generation, cmds_wire);
   free(cmds_wire);
   if (dig_n <= 0 || (size_t)dig_n >= dig_cap)
   {
      free(dig_input);
      cJSON_Delete(bounded);
      return NULL;
   }

   char hex[65];
   int sha_ok = aimee_sha256_hex(dig_input, (size_t)dig_n, hex) == 0;
   free(dig_input);
   if (!sha_ok)
   {
      cJSON_Delete(bounded);
      return NULL;
   }

   char digest[80];
   snprintf(digest, sizeof(digest), "sha256:%s", hex);

   cJSON *out = cJSON_CreateObject();
   if (!out)
   {
      cJSON_Delete(bounded);
      return NULL;
   }
   if (!cJSON_AddNumberToObject(out, "schema", 1) ||
       !cJSON_AddStringToObject(out, "surface", "cli") ||
       !cJSON_AddNumberToObject(out, "generation", (double)generation) ||
       !cJSON_AddStringToObject(out, "digest", digest) ||
       !cJSON_AddNumberToObject(out, "budget_tokens", limit_tokens) ||
       !cJSON_AddNumberToObject(out, "token_estimate", estimate_tokens_bytes(used_bytes)) ||
       !cJSON_AddBoolToObject(out, "truncated", truncated) ||
       !cJSON_AddItemToObject(out, "commands", bounded))
   {
      cJSON_Delete(out);
      return NULL;
   }

   if (http_status_out)
      *http_status_out = 200;
   return out;

fail_source:
   cJSON_Delete(all_entries);
   if (http_status_out)
      *http_status_out = 502;
   return NULL;
}
