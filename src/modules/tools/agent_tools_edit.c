/* agent_tools_edit.c: surgical string-replacement and anchor-verified file edits.
 * Split from agent_tools_dispatch.c so file-editing flows remain cohesive and
 * separate from tool-name routing. */
#include "aimee.h"
#include <aimee/tools/agent_tools.h>
#include "agent_tools_internal.h"
#include "anchor_snapshot.h"
#include "diff.h"
#include "edit_anchored.h"

/* At/above this many lines, a single anchored replace_range/delete_range rewrite
 * is advised to use edit_symbol instead (roundtable P5-completion guardrail). */
#define EDIT_LARGE_SPAN_LINES 8

/* Surgical edit: replace old_string with new_string in an existing file.
 * Reads the whole file (raw, untruncated — tool_read_file caps at 4 KB and
 * would corrupt a round-trip), checks old_string is present and unique (unless
 * replace_all), then writes through tool_write_file, which re-resolves the
 * path, enforces the parent-write guard, and returns the structured diff. */
char *tool_edit_file(const char *path, const char *old_string, const char *new_string,
                     int replace_all)
{
   if (!path || !path[0])
      return safe_strdup("error: missing 'path' parameter");
   if (!old_string || !old_string[0])
      return safe_strdup("error: missing or empty 'old_string' parameter");
   if (!new_string)
      new_string = "";
   /* Fail fast for a read-only delegate: the edit's write-back routes through
    * the gated tool_write_file, but reject up front so we don't read/process. */
   if (agent_tools_readonly_delegate_blocks())
      return safe_strdup("error: write blocked: read-only delegate (not write-capable)");

   char cwd_path[MAX_PATH_LEN];
   const char *actual_path = path_in_thread_cwd(path, cwd_path, sizeof(cwd_path));

   /* Read through the workspace provider (shared = direct fs). The write back
    * already routes through the provider via tool_write_file below. */
   char *content = NULL;
   size_t rd = 0;
   char *read_err = agent_tools_ws_read_editable(actual_path, &content, &rd);
   if (read_err)
      return read_err;
   (void)rd;

   /* Count non-overlapping occurrences of old_string. */
   size_t old_len = strlen(old_string);
   size_t count = 0;
   for (const char *p = content; (p = strstr(p, old_string)) != NULL; p += old_len)
      count++;

   if (count == 0)
   {
      free(content);
      return safe_strdup("error: old_string not found in file; read the file and copy the exact "
                         "text (including whitespace and indentation) into old_string");
   }
   if (count > 1 && !replace_all)
   {
      free(content);
      char errbuf[256];
      snprintf(errbuf, sizeof(errbuf),
               "error: old_string occurs %zu times; add surrounding context to make it unique, "
               "or set replace_all=true to replace every occurrence",
               count);
      return safe_strdup(errbuf);
   }

   size_t new_len = strlen(new_string);
   size_t reps = replace_all ? count : 1;
   size_t content_len = strlen(content);
   char *out = malloc(content_len + reps * new_len - reps * old_len + 1);
   if (!out)
   {
      free(content);
      return safe_strdup("error: out of memory");
   }

   char *dst = out;
   const char *src = content;
   size_t done = 0;
   const char *m;
   while (done < reps && (m = strstr(src, old_string)) != NULL)
   {
      size_t prefix = (size_t)(m - src);
      memcpy(dst, src, prefix);
      dst += prefix;
      memcpy(dst, new_string, new_len);
      dst += new_len;
      src = m + old_len;
      done++;
   }
   size_t rem = strlen(src);
   memcpy(dst, src, rem);
   dst += rem;
   *dst = '\0';

   char *result = tool_write_file(path, out);
   free(content);
   free(out);
   return result;
}

/* Anchored, transactional edit: verify each cited anchor against its read
 * snapshot, apply the whole batch atomically (bottom-first, server owns
 * offsets), and write back preserving unchanged bytes. On drift returns a
 * structured stale_anchor payload carrying a fresh snapshot + re-anchored
 * context; the model retries without a blind re-read. dry_run previews the
 * unified diff + structural blast radius without writing. */
char *tool_edit_file_anchored(const char *path, const char *snapshot_id, cJSON *edits, int dry_run)
{
   if (!path || !path[0])
      return safe_strdup("error: missing 'path' parameter");
   if (!snapshot_id || !snapshot_id[0])
      return safe_strdup("error: missing 'snapshot_id'; read the file first to obtain one");

   char cwd_path[MAX_PATH_LEN];
   const char *actual_path = path_in_thread_cwd(path, cwd_path, sizeof(cwd_path));

   char *content = NULL;
   size_t rd = 0;
   char *read_err = agent_tools_ws_read_editable(actual_path, &content, &rd);
   if (read_err)
      return read_err;

   anchor_snapshot_t snap;
   if (!anchor_snapshot_get_copy(snapshot_id, &snap))
   {
      free(content);
      cJSON *o = cJSON_CreateObject();
      cJSON_AddStringToObject(o, "status", "snapshot_expired");
      cJSON_AddStringToObject(o, "path", actual_path);
      cJSON_AddStringToObject(o, "hint",
                              "snapshot_id unknown or evicted; re-read the file to mint a fresh "
                              "snapshot, then retry the edits against it");
      char *out = cJSON_PrintUnformatted(o);
      cJSON_Delete(o);
      return out ? out : safe_strdup("error: out of memory");
   }

   edit_anchored_result_t res;
   int rc = edit_anchored_plan(content, rd, &snap, edits, &res);
   anchor_snapshot_dispose(&snap);

   if (rc != 0)
   {
      /* rejection: mint a fresh snapshot over the current bytes so the model can
       * retry immediately against valid anchors */
      char fresh[ANCHOR_SNAPSHOT_ID_MAX];
      char resolved[MAX_PATH_LEN];
      const char *verr = guardrails_check_sensitive_path(actual_path, resolved, sizeof(resolved));
      if (!verr && anchor_snapshot_create(resolved, content, rd, fresh) == 0)
         cJSON_AddStringToObject(res.reject, "snapshot_id", fresh);
      cJSON_AddStringToObject(res.reject, "path", actual_path);
      char *out = cJSON_PrintUnformatted(res.reject);
      cJSON_Delete(res.reject);
      free(content);
      return out ? out : safe_strdup("error: out of memory");
   }

   if (dry_run)
   {
      cJSON *payload = cJSON_CreateObject();
      cJSON_AddStringToObject(payload, "status", "dry_run");
      cJSON_AddStringToObject(payload, "path", actual_path);
      diff_result_t dr;
      if (diff_compute(content, res.new_text, &dr) == 0)
      {
         char *summary = diff_format_summary(&dr);
         char *unified = diff_format_unified(content, res.new_text, &dr);
         cJSON_AddStringToObject(payload, "summary", summary ? summary : "no change");
         cJSON_AddItemToObject(payload, "diff", diff_result_to_json(&dr));
         if (unified && unified[0])
            cJSON_AddStringToObject(payload, "unified_diff", unified);
         free(summary);
         free(unified);
      }
      /* structural blast radius (fail-open: skipped when the code index/sidecar
       * is unavailable) */
      char abs_path[MAX_PATH_LEN];
      normalize_path(path, cwd_path, abs_path, sizeof(abs_path));
      char blast[1024];
      if (agent_tools_format_blast_radius_advisory(abs_path, blast, sizeof(blast)))
         cJSON_AddStringToObject(payload, "blast_radius", blast);
      char *out = cJSON_PrintUnformatted(payload);
      cJSON_Delete(payload);
      free(content);
      free(res.new_text);
      return out ? out : safe_strdup("error: out of memory");
   }

   /* commit: route write-back through the guarded tool_write_file (read-only /
    * parent-worktree guards + structured diff payload) */
   char *result = tool_write_file(path, res.new_text);
   free(content);
   free(res.new_text);

   /* Deterministic steering guardrail (roundtable, P5 completion): a large
    * single-span rewrite via a hand-built replace_range is exactly where small
    * models fumble the multi-line anchors (the MiniMax whole-func regression).
    * When any op rewrites >= EDIT_LARGE_SPAN_LINES lines, advise edit_symbol,
    * which resolves the whole span server-side. Advisory only — never blocks. */
   if (result && strncmp(result, "error:", 6) != 0 &&
       !strstr(result, "\"status\":\"stale_anchor\""))
   {
      int max_span = 0;
      int ne = cJSON_IsArray(edits) ? cJSON_GetArraySize(edits) : 0;
      for (int i = 0; i < ne; i++)
      {
         cJSON *e = cJSON_GetArrayItem(edits, i);
         cJSON *op = cJSON_GetObjectItem(e, "op");
         if (!op || !cJSON_IsString(op) ||
             (strcmp(op->valuestring, "replace_range") != 0 &&
              strcmp(op->valuestring, "delete_range") != 0))
            continue;
         cJSON *from = cJSON_GetObjectItem(e, "from");
         cJSON *to = cJSON_GetObjectItem(e, "to");
         int fo = 0, to_ord = 0;
         unsigned tag = 0;
         if (from && cJSON_IsString(from) && to && cJSON_IsString(to) &&
             anchor_parse(from->valuestring, &fo, &tag) == 0 &&
             anchor_parse(to->valuestring, &to_ord, &tag) == 0)
         {
            int span = to_ord - fo + 1;
            if (span > max_span)
               max_span = span;
         }
      }
      if (max_span >= EDIT_LARGE_SPAN_LINES)
      {
         cJSON *rj = cJSON_Parse(result);
         if (rj)
         {
            cJSON_AddStringToObject(
                rj, "advisory",
                "large multi-line rewrite: for a whole function/type prefer edit_symbol "
                "(the server resolves the span from the symbol name) over a hand-built "
                "replace_range — small models anchor multi-line ranges unreliably.");
            char *aug = cJSON_PrintUnformatted(rj);
            cJSON_Delete(rj);
            if (aug)
            {
               free(result);
               result = aug;
            }
         }
      }
   }
   return result;
}
