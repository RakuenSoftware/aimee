/* kb_http_search.c: POST /v1/search typed-facet artifact filter (deep-curator).
 *
 * Split out of kb_http.c so the route dispatcher stays under the file-size
 * limit. The precision guarantee lives in kb_store_artifact_filter_facets; this file
 * only parses the `filters` object and shapes the response. Response JSON is
 * built with cJSON so escaping is handled for us. */

#include "kb_http_search.h"
#include "config.h"
#include "kb_http_json.h"
#include "modules/kb/c/kb_store.h"
#include "kb_reqctx.h"
#include "kb_scope.h"
#include "modules/kb/c/artifacts.h"
#include "modules/kb/c/kb_releases.h"
#include "cJSON.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define KBHS_MAX_HITS 100

static int kbhs_error(char *out_buf, int out_cap, int status, const char *message)
{
   snprintf(out_buf, (size_t)out_cap, "{\"error\":\"%s\"}", message);
   return status;
}

int kb_http_search_project_scope(const char *body, char *project, size_t project_cap,
                                 int *all_projects, char *out_buf, int out_cap)
{
   project[0] = '\0';
   *all_projects = 0;
   cJSON *root = cJSON_Parse(body ? body : "{}");
   if (!root)
      return kbhs_error(out_buf, out_cap, 400, "invalid json");
   const cJSON *jp = cJSON_GetObjectItemCaseSensitive(root, "project");
   const cJSON *js = cJSON_GetObjectItemCaseSensitive(root, "scope");
   /* Settle the shape of "scope" before reading it: absent defaults to
    * "current", present-but-not-a-string is a client error. Reading
    * js->valuestring first and only then testing `js` for NULL read as a
    * null-deref to cppcheck (nullPointerRedundantCheck), which is what the
    * ratchet caught -- and it is genuinely harder to follow. After this guard
    * js is either NULL or a string, so the default below needs no type test. */
   if (js && !cJSON_IsString(js))
   {
      cJSON_Delete(root);
      return kbhs_error(out_buf, out_cap, 400, "scope must be current or all");
   }
   const char *scope = js ? js->valuestring : "current";
   if (strcmp(scope, "current") != 0 && strcmp(scope, "all") != 0)
   {
      cJSON_Delete(root);
      snprintf(out_buf, (size_t)out_cap,
               "{\"error\":{\"type\":\"invalid_scope\",\"message\":\"scope must be current or "
               "all\"}}");
      return 400;
   }
   if (cJSON_IsString(jp) && jp->valuestring[0])
   {
      if (strlen(jp->valuestring) >= project_cap)
      {
         cJSON_Delete(root);
         return kbhs_error(out_buf, out_cap, 400, "project id is too long");
      }
      snprintf(project, project_cap, "%s", jp->valuestring);
   }

   const char *verified_kind = NULL;
   const char *verified_id = NULL;
   int verified = kb_reqctx_verified_scope(&verified_kind, &verified_id);
   if (strcmp(scope, "all") == 0)
   {
      cJSON_Delete(root);
      /* A service credential is the managed deployment's data-plane identity:
       * it spans projects but remains tenant-bounded by the resolved caller
       * context and is still excluded from administrative routes. */
      if (verified && strcmp(verified_kind, KB_SCOPE_KIND_SERVICE) != 0)
      {
         snprintf(out_buf, (size_t)out_cap,
                  "{\"error\":{\"type\":\"forbidden\",\"message\":\"a scoped credential "
                  "cannot search all projects\"}}");
         return 403;
      }
      *all_projects = 1;
      return 0;
   }

   if (!project[0] && verified && strcmp(verified_kind, "project") == 0)
      snprintf(project, project_cap, "%s", verified_id);
   if (project[0] && verified && strcmp(verified_kind, "project") == 0 &&
       strcmp(project, verified_id) != 0)
   {
      cJSON_Delete(root);
      snprintf(out_buf, (size_t)out_cap,
               "{\"error\":{\"type\":\"forbidden\",\"message\":\"project is outside the "
               "verified credential scope\"}}");
      return 403;
   }
   cJSON_Delete(root);
   if (project[0])
      return 0;
   snprintf(out_buf, (size_t)out_cap,
            "{\"error\":{\"type\":\"scope_required\",\"message\":\"no active project is "
            "available; pass project or scope=all explicitly\"}}");
   return 409;
}

int kb_http_search_validate_backend(const char *body, char *out_buf, int out_cap)
{
   cJSON *root = cJSON_Parse(body);
   const cJSON *error = root ? cJSON_GetObjectItemCaseSensitive(root, "error") : NULL;
   const cJSON *results = root ? cJSON_GetObjectItemCaseSensitive(root, "results") : NULL;
   int status = 0;
   if (cJSON_IsString(error))
   {
      snprintf(out_buf, (size_t)out_cap, "%s", body);
      status = 503;
   }
   else if (!cJSON_IsObject(root) || !cJSON_IsArray(results))
      status = kbhs_error(out_buf, out_cap, 503, "invalid search backend response");
   cJSON_Delete(root);
   return status;
}

/* Pick a short excerpt from a known narrative field of the payload. */
static void kbhs_excerpt(const char *payload_json, char *out, size_t out_cap)
{
   out[0] = '\0';
   cJSON *pl = payload_json ? cJSON_Parse(payload_json) : NULL;
   if (!pl)
      return;
   static const char *const keys[] = {"summary", "narrative", "intent", "title"};
   for (size_t k = 0; k < sizeof(keys) / sizeof(keys[0]); k++)
   {
      const cJSON *v = cJSON_GetObjectItemCaseSensitive(pl, keys[k]);
      if (cJSON_IsString(v) && v->valuestring[0])
      {
         snprintf(out, out_cap, "%s", v->valuestring);
         break;
      }
   }
   cJSON_Delete(pl);
}

int kb_http_search_facets(const char *body, const char *project, int all_projects, char *out_buf,
                          int out_cap)
{
   cJSON *req = cJSON_Parse(body ? body : "");
   cJSON *filters = req ? cJSON_GetObjectItemCaseSensitive(req, "filters") : NULL;
   if (!cJSON_IsObject(filters) || cJSON_GetArraySize(filters) == 0)
   {
      cJSON_Delete(req);
      return -1; /* no filters → caller falls through to ranked search */
   }

   const cJSON *fs = cJSON_GetObjectItemCaseSensitive(filters, "status");
   const cJSON *fpr = cJSON_GetObjectItemCaseSensitive(filters, "priority");
   const cJSON *fk = cJSON_GetObjectItemCaseSensitive(filters, "kind");
   const cJSON *fc = cJSON_GetObjectItemCaseSensitive(filters, "component");

   const cJSON *mr = cJSON_GetObjectItemCaseSensitive(req, "max_results");
   int fmax = cJSON_IsNumber(mr) ? (int)mr->valuedouble : 10;
   if (fmax < 1)
      fmax = 1;
   if (fmax > KBHS_MAX_HITS)
      fmax = KBHS_MAX_HITS;

   /* Bind to the active release by default; an explicit "release_id" in the
    * body overrides (0 means search across all releases). */
   const cJSON *rel = cJSON_GetObjectItemCaseSensitive(req, "release_id");
   int64_t release_id =
       cJSON_IsNumber(rel) ? (int64_t)rel->valuedouble : kb_store_kb_release_get_active();

   kb_store_artifact_row_t *rows = calloc((size_t)fmax, sizeof(*rows));
   int rn = -1;
   if (rows)
   {
      const char *kind = cJSON_IsString(fk) ? fk->valuestring : NULL;
      const char *status = cJSON_IsString(fs) ? fs->valuestring : NULL;
      const char *priority = cJSON_IsString(fpr) ? fpr->valuestring : NULL;
      const char *component = cJSON_IsString(fc) ? fc->valuestring : NULL;
      if (all_projects && project && project[0])
      {
         rn = kb_store_artifact_filter_facets_scoped(release_id, project, NULL, kind, status,
                                                     priority, component, rows, fmax);
         if (rn >= 0 && rn < fmax)
         {
            int tail = kb_store_artifact_filter_facets_scoped(
                release_id, NULL, project, kind, status, priority, component, rows + rn, fmax - rn);
            rn = tail < 0 ? -1 : rn + tail;
         }
      }
      else
         rn =
             kb_store_artifact_filter_facets_scoped(release_id, all_projects ? NULL : project, NULL,
                                                    kind, status, priority, component, rows, fmax);
   }

   cJSON *resp = cJSON_CreateObject();
   cJSON *hits = cJSON_AddArrayToObject(resp, "hits");
   for (int i = 0; i < rn; i++)
   {
      char excerpt[256];
      kbhs_excerpt(rows[i].payload_json, excerpt, sizeof(excerpt));

      cJSON *hit = cJSON_CreateObject();
      cJSON_AddStringToObject(hit, "project",
                              strcmp(rows[i].scope_kind, "project") == 0 ? rows[i].scope_id : "");
      cJSON_AddStringToObject(hit, "artifact_id", rows[i].id);
      cJSON_AddNumberToObject(hit, "score", 1.0);
      cJSON_AddStringToObject(hit, "kind", rows[i].kind);
      cJSON_AddStringToObject(hit, "scope_kind", rows[i].scope_kind);
      cJSON_AddStringToObject(hit, "scope_id", rows[i].scope_id);
      cJSON_AddStringToObject(hit, "excerpt", excerpt);
      cJSON_AddItemToObject(hit, "citations", cJSON_CreateArray());
      cJSON_AddItemToArray(hits, hit);
   }
   cJSON_AddNullToObject(resp, "next_cursor");
   cJSON_AddNumberToObject(resp, "total_hits", rn < 0 ? 0 : rn);
   cJSON_AddStringToObject(resp, "fusion_mode_used", "facet");
   /* Cite the release the results are bound to (null when unbound). */
   if (release_id > 0)
      cJSON_AddNumberToObject(resp, "release_id", (double)release_id);
   else
      cJSON_AddNullToObject(resp, "release_id");

   char *json = cJSON_PrintUnformatted(resp);
   cJSON_Delete(resp);
   free(rows);
   cJSON_Delete(req);

   int status = 200;
   if (rn < 0 || !json)
   {
      snprintf(out_buf, (size_t)out_cap, "{\"error\":\"facet search unavailable\"}");
      status = 503;
   }
   else if ((int)strlen(json) + 1 > out_cap)
   {
      snprintf(out_buf, (size_t)out_cap, "{\"error\":\"response too large\"}");
      status = 500;
   }
   else
   {
      snprintf(out_buf, (size_t)out_cap, "%s", json);
   }
   free(json);
   return status;
}

extern char *kb_search_json_scoped_ex(const char *preferred_project, int all_projects,
                                      const char *query, const char *embedding_cmd, int max_results,
                                      const char *fusion_mode_override);

int kb_http_handle_search_and_artifacts(const char *method, const char *path,
                                        const char *query_string, const char *body, char *out_buf,
                                        int out_cap)
{
   if (strcmp(path, "/v1/search") == 0)
   {
      if (strcmp(method, "POST") != 0)
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"method not allowed\"}");
         return 405;
      }
      /* §2c: while a dim-change re-embed is in flight the vector store is being
       * rebuilt at the new dim; serving against it would return partial/empty
       * results. Refuse explicitly (503) rather than mislead. */
      if (kb_store_reembed_in_progress_get(NULL, NULL) == 1)
      {
         snprintf(out_buf, (size_t)out_cap,
                  "{\"error\":\"re-embedding in progress, retry shortly\",\"status\":"
                  "\"maintenance\"}");
         return 503;
      }
      char query[512] = "";
      if (!kb_http_json_str(body, "query", query, sizeof(query)) || !query[0])
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"missing query\"}");
         return 400;
      }

      char project[256] = "";
      int all_projects = 0;
      int scope_status = kb_http_search_project_scope(body, project, sizeof(project), &all_projects,
                                                      out_buf, out_cap);
      if (scope_status)
         return scope_status;

      /* Typed-facet artifact path (deep-curator): when a `filters` object is
       * present, narrow over the artifact narrative payload and return only
       * matching artifacts (filter precision = 1.0). Returns -1 to fall through
       * to the default ranked search when no filters were supplied. */
      {
         int fr = kb_http_search_facets(body, project, all_projects, out_buf, out_cap);
         if (fr >= 0)
            return fr;
      }

      char fusion_mode[64] = "";
      kb_http_json_str(body, "fusion_mode", fusion_mode, sizeof(fusion_mode));
      int max_results = kb_http_json_int(body, "max_results", 10);
      if (max_results < 1)
         max_results = 1;
      if (max_results > 100)
         max_results = 100;

      /* Embed the query with the SAME embedder as the corpus. Passing NULL
       * here falls back to "builtin", so a corpus produced by the managed LLM
       * would be queried with a 384-dimensional hash vector. Resolve the full
       * deployment default (explicit command, EMBEDDER_URL, or
       * SYNTHESIS_ENDPOINT), not just the raw config field. */
      char embed_cmd[256] = "";
      kb_http_json_str(body, "embedding_command", embed_cmd, sizeof(embed_cmd));
      if (!embed_cmd[0])
      {
         if (config_present())
            snprintf(embed_cmd, sizeof(embed_cmd), "%s", config_embedder_command_current(NULL));
      }
      char *raw =
          kb_search_json_scoped_ex(project, all_projects, query, embed_cmd[0] ? embed_cmd : NULL,
                                   max_results, fusion_mode[0] ? fusion_mode : NULL);
      if (!raw)
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"search unavailable\"}");
         return 503;
      }

      int backend_status = kb_http_search_validate_backend(raw, out_buf, out_cap);
      if (backend_status)
      {
         free(raw);
         return backend_status;
      }

      char used_mode[64] = "rrf";
      kb_http_json_str(raw, "fusion_mode", used_mode, sizeof(used_mode));

      int pos = 0;
      pos = kb_http_js_appendf(out_buf, pos, out_cap, "{\"hits\":[");
      int hit_count = 0;
      const char *rp = strstr(raw, "\"results\":[");
      if (rp)
      {
         rp += 11;
         while (*rp && pos + 64 < out_cap)
         {
            while (*rp == ' ' || *rp == ',' || *rp == '\n' || *rp == '\r')
               rp++;
            if (*rp != '{')
               break;

            /* Find end of this object */
            const char *obj_end = rp + 1;
            int depth = 1;
            while (*obj_end && depth > 0)
            {
               if (*obj_end == '{')
                  depth++;
               else if (*obj_end == '}')
                  depth--;
               obj_end++;
            }

            char fp[256] = "";
            char hit_project[256] = "";
            char content[512] = "";
            char score_s[32] = "0.0";

            const char *pj = strstr(rp, "\"project\":\"");
            if (pj && pj < obj_end)
            {
               pj += 11;
               size_t i = 0;
               while (*pj && *pj != '"' && i < sizeof(hit_project) - 1)
               {
                  if (*pj == '\\' && *(pj + 1))
                     pj++;
                  hit_project[i++] = *pj++;
               }
               hit_project[i] = '\0';
            }

            const char *f = strstr(rp, "\"file_path\":\"");
            if (f && f < obj_end)
            {
               f += 13;
               size_t i = 0;
               while (*f && *f != '"' && i < sizeof(fp) - 1)
               {
                  if (*f == '\\' && *(f + 1))
                     f++;
                  fp[i++] = *f++;
               }
               fp[i] = '\0';
            }

            const char *co = strstr(rp, "\"content\":\"");
            if (co && co < obj_end)
            {
               co += 11;
               size_t i = 0;
               while (*co && *co != '"' && i < sizeof(content) - 1)
               {
                  if (*co == '\\' && *(co + 1))
                     co++;
                  content[i++] = *co++;
               }
               content[i] = '\0';
            }

            const char *sc = strstr(rp, "\"score\":");
            if (sc && sc < obj_end)
            {
               sc += 8;
               while (*sc == ' ')
                  sc++;
               size_t i = 0;
               while (i < sizeof(score_s) - 1 &&
                      (*sc == '-' || (*sc >= '0' && *sc <= '9') || *sc == '.' || *sc == 'e' ||
                       *sc == 'E' || *sc == '+'))
                  score_s[i++] = *sc++;
               score_s[i] = '\0';
            }

            /* doc_id keys the row to its feature_rows for the learning-to-rank
             * outcome capture; additive, existing consumers ignore it. */
            char doc_id_s[32] = "0";
            const char *di = strstr(rp, "\"doc_id\":");
            if (di && di < obj_end)
            {
               di += 9;
               while (*di == ' ')
                  di++;
               size_t i = 0;
               while (i < sizeof(doc_id_s) - 1 && ((*di >= '0' && *di <= '9') || *di == '-'))
                  doc_id_s[i++] = *di++;
               doc_id_s[i] = '\0';
               if (!doc_id_s[0])
                  doc_id_s[0] = '0', doc_id_s[1] = '\0';
            }

            if (hit_count > 0)
               out_buf[pos++] = ',';
            pos = kb_http_js_appendf(out_buf, pos, out_cap, "{\"artifact_id\":\"");
            pos = kb_http_json_escape(fp, out_buf, pos, out_cap);
            pos = kb_http_js_appendf(out_buf, pos, out_cap, "\",\"project\":\"");
            pos = kb_http_json_escape(hit_project, out_buf, pos, out_cap);
            pos = kb_http_js_appendf(
                out_buf, pos, out_cap,
                "\",\"score\":%s,\"doc_id\":%s,\"kind\":\"doc_chunk\",\"excerpt\":\"",
                score_s[0] ? score_s : "0.0", doc_id_s);
            pos = kb_http_json_escape(content, out_buf, pos, out_cap);
            pos = kb_http_js_appendf(out_buf, pos, out_cap, "\",\"citations\":[]}");
            hit_count++;
            rp = obj_end;
         }
      }

      pos = kb_http_js_appendf(out_buf, pos, out_cap,
                               "],\"next_cursor\":null,\"total_hits\":%d,"
                               "\"fusion_mode_used\":\"%s\"}",
                               hit_count, used_mode);
      free(raw);
      return 200;
   }

   /* GET /v1/artifacts/{id}/links */
   {
      char seg0[32] = "", seg1[64] = "", seg2[64] = "", seg3[32] = "";
      kb_http_path_seg(path, 0, seg0, sizeof(seg0));
      kb_http_path_seg(path, 1, seg1, sizeof(seg1));
      kb_http_path_seg(path, 2, seg2, sizeof(seg2));
      kb_http_path_seg(path, 3, seg3, sizeof(seg3));

      if (strcmp(seg0, "v1") == 0 && strcmp(seg1, "artifacts") == 0 && seg2[0] &&
          strcmp(seg3, "links") == 0)
      {
         if (strcmp(method, "GET") != 0)
         {
            snprintf(out_buf, (size_t)out_cap, "{\"error\":\"method not allowed\"}");
            return 405;
         }
         kb_store_artifact_link_row_t links[64];
         int nlinks = kb_store_artifact_links_read(seg2, links, 64);
         if (nlinks < 0)
         {
            snprintf(out_buf, (size_t)out_cap, "{\"error\":\"not found\"}");
            return 404;
         }
         int pos = 0;
         pos = kb_http_js_appendf(out_buf, pos, out_cap, "{\"artifact_id\":\"");
         pos = kb_http_json_escape(seg2, out_buf, pos, out_cap);
         pos = kb_http_js_appendf(out_buf, pos, out_cap, "\",\"links\":[");
         for (int i = 0; i < nlinks && pos + 64 < out_cap; i++)
         {
            if (i > 0)
               out_buf[pos++] = ',';
            pos = kb_http_js_appendf(out_buf, pos, out_cap, "{\"to_id\":\"");
            pos = kb_http_json_escape(links[i].to_id, out_buf, pos, out_cap);
            pos = kb_http_js_appendf(out_buf, pos, out_cap, "\",\"link_kind\":\"");
            pos = kb_http_json_escape(links[i].link_kind, out_buf, pos, out_cap);
            pos = kb_http_js_appendf(out_buf, pos, out_cap, "\"}");
         }
         pos = kb_http_js_appendf(out_buf, pos, out_cap, "]}");
         return 200;
      }

      /* GET /v1/artifacts/{id} */
      if (strcmp(seg0, "v1") == 0 && strcmp(seg1, "artifacts") == 0 && seg2[0] && !seg3[0])
      {
         if (strcmp(method, "GET") != 0)
         {
            snprintf(out_buf, (size_t)out_cap, "{\"error\":\"method not allowed\"}");
            return 405;
         }
         kb_store_artifact_row_t row;
         kb_store_artifact_citation_t citations[8];
         int ncitations = 0;
         if (kb_store_artifact_read(seg2, &row, citations, 8, &ncitations) != 0)
         {
            snprintf(out_buf, (size_t)out_cap, "{\"error\":\"not found\"}");
            return 404;
         }
         int pos = 0;
         pos = kb_http_js_appendf(out_buf, pos, out_cap, "{\"id\":\"");
         pos = kb_http_json_escape(row.id, out_buf, pos, out_cap);
         pos = kb_http_js_appendf(out_buf, pos, out_cap, "\",\"kind\":\"");
         pos = kb_http_json_escape(row.kind, out_buf, pos, out_cap);
         pos = kb_http_js_appendf(out_buf, pos, out_cap, "\",\"state\":\"");
         pos = kb_http_json_escape(row.state, out_buf, pos, out_cap);
         pos = kb_http_js_appendf(out_buf, pos, out_cap, "\",\"scope_kind\":\"");
         pos = kb_http_json_escape(row.scope_kind, out_buf, pos, out_cap);
         pos = kb_http_js_appendf(out_buf, pos, out_cap, "\",\"scope_id\":\"");
         pos = kb_http_json_escape(row.scope_id, out_buf, pos, out_cap);
         pos = kb_http_js_appendf(out_buf, pos, out_cap,
                                  "\",\"confidence\":%.6f,\"payload\":%s,\"citations\":[",
                                  row.confidence, row.payload_json[0] ? row.payload_json : "{}");
         for (int i = 0; i < ncitations && pos + 64 < out_cap; i++)
         {
            if (i > 0)
               out_buf[pos++] = ',';
            pos = kb_http_js_appendf(out_buf, pos, out_cap, "{\"source_kind\":\"");
            pos = kb_http_json_escape(citations[i].source_kind, out_buf, pos, out_cap);
            pos = kb_http_js_appendf(out_buf, pos, out_cap, "\",\"source_id\":\"");
            pos = kb_http_json_escape(citations[i].source_id, out_buf, pos, out_cap);
            pos = kb_http_js_appendf(out_buf, pos, out_cap, "\"}");
         }
         pos = kb_http_js_appendf(out_buf, pos, out_cap, "],\"updated_at\":\"");
         pos = kb_http_json_escape(row.updated_at, out_buf, pos, out_cap);
         pos = kb_http_js_appendf(out_buf, pos, out_cap, "\"}");
         return 200;
      }
   }

   /* GET /v1/invalidations?since=<id> — deep-curator invalidation event feed.
    * Returns curator invalidation events (a source doc changed and its derived
    * artifacts were marked stale) with id > since, plus a next_cursor for the
    * caller to resume from. This is the pollable feed a future WebSocket push
    * would broadcast. */
   if (strcmp(path, "/v1/invalidations") == 0)
   {
      if (strcmp(method, "GET") != 0)
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"method not allowed\"}");
         return 405;
      }
      char since_s[32] = "";
      long long since = 0;
      if (kb_http_qparam(query_string, "since", since_s, sizeof(since_s)))
         since = strtoll(since_s, NULL, 10);

      kb_store_curator_invalidation_t evs[128];
      int n = kb_store_curator_invalidations_since((int64_t)since, evs, 128);

      cJSON *root = cJSON_CreateObject();
      cJSON *arr = cJSON_AddArrayToObject(root, "invalidations");
      long long cursor = since;
      for (int i = 0; i < n; i++)
      {
         cJSON *o = cJSON_CreateObject();
         cJSON_AddNumberToObject(o, "id", (double)evs[i].id);
         cJSON_AddStringToObject(o, "source_kind", evs[i].source_kind);
         cJSON_AddStringToObject(o, "source_id", evs[i].source_id);
         cJSON_AddNumberToObject(o, "artifacts_stale", evs[i].artifacts_stale);
         cJSON_AddStringToObject(o, "created_at", evs[i].created_at);
         cJSON_AddItemToArray(arr, o);
         if (evs[i].id > cursor)
            cursor = evs[i].id;
      }
      cJSON_AddNumberToObject(root, "next_cursor", (double)cursor);
      char *js = cJSON_PrintUnformatted(root);
      cJSON_Delete(root);
      if (js)
      {
         snprintf(out_buf, (size_t)out_cap, "%s", js);
         free(js);
      }
      return 200;
   }
   return -1;
}
