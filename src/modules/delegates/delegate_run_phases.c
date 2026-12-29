/* delegate_run_phases.c: self-contained phases lifted out of delegate_worker
 * (server_compute.c) to keep that file under the line cap. Verbatim moves; none
 * touch the worker's thread-local run state (delegation depth/parent,
 * session override) — those stay in server_compute.c's delegate_run_ctx.
 *
 *   delegate_file_snapshot / _changed - mtime+size snapshot of a named path
 *   delegate_record_exit_metrics      - persist observational exit metrics
 *   delegate_detect_noop_write        - flag a write delegate that changed nothing
 */
#include <aimee/delegates/delegate_run_phases.h>

#include "aimee.h"
#include "agent.h"
#include "agent_config.h"
#include "cmd_agent_delegate_impl.h"
#include "db1_client/delegate_learning.h"
#include "db1_client/interaction_events.h"
#include "guardrails.h" /* git_repo_root, is_aimee_worktree_path */
#include "log.h"
#include "util.h"                      /* run_cmd, run_cmd_set_cwd */
#include <aimee/workspace/workspace.h> /* worktree_* helpers */
#include "cJSON.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <aimee/delegates/delegate_launch_args.h>

static delegate_exit_classify_provider_fn g_exit_classify_provider = NULL;

void delegate_register_exit_classify_provider(delegate_exit_classify_provider_fn fn)
{
   g_exit_classify_provider = fn;
}

int delegate_exit_classify_via_provider(const uint8_t *req, size_t req_len, uint8_t *resp,
                                        size_t resp_cap, size_t *resp_len)
{
   if (!g_exit_classify_provider)
      return -1;
   return g_exit_classify_provider(req, req_len, resp, resp_cap, resp_len);
}

static long delegate_stat_mtime_nsec(const struct stat *st)
{
   return st->st_mtim.tv_nsec;
}

delegate_file_snapshot_t delegate_file_snapshot(const char *path)
{
   delegate_file_snapshot_t snap;
   memset(&snap, 0, sizeof(snap));
   struct stat st;
   if (path && stat(path, &st) == 0)
   {
      snap.exists = 1;
      snap.mtime_sec = st.st_mtime;
      snap.mtime_nsec = delegate_stat_mtime_nsec(&st);
      snap.size = (long long)st.st_size;
   }
   return snap;
}

static int delegate_file_snapshot_changed(delegate_file_snapshot_t before,
                                          delegate_file_snapshot_t after)
{
   return before.exists != after.exists || before.mtime_sec != after.mtime_sec ||
          before.mtime_nsec != after.mtime_nsec || before.size != after.size;
}

/* Keep operational exit metrics separate from reusable experience. Canonical
 * child terminals and their protected parent binding are the sole learning
 * source; result text and process rc cannot create a second unbound learning
 * or failed-approach record. This does not alter the execution result. */
int delegate_record_exit_metrics(const char *sid, const char *role, const agent_result_t *result,
                                 int rc, int max_turns, agent_config_t *acfg, agent_t *target_agent,
                                 const char *source_ref)
{
   dl_exit_metrics_t dlm;
   memset(&dlm, 0, sizeof(dlm));
   dlm.session_id = sid;
   dlm.role = role;
   dlm.turns = result->turns;
   dlm.tool_calls = result->tool_calls;
   dlm.success = (rc == 0);
   dlm.error = result->error[0] ? result->error : NULL;
   dlm.max_turns_limit = max_turns > 0 ? max_turns : 0;
   dlm.had_writes = -1;
   dl_classification_t dlc;
   memset(&dlc, 0, sizeof(dlc));
   int classified_by_module = 0;
   cJSON *ec_req = cJSON_CreateObject();
   if (ec_req)
   {
      cJSON_AddNumberToObject(ec_req, "version", 1);
      cJSON_AddStringToObject(ec_req, "role", role ? role : "");
      cJSON_AddNumberToObject(ec_req, "turns", result->turns);
      cJSON_AddNumberToObject(ec_req, "tool_calls", result->tool_calls);
      cJSON_AddBoolToObject(ec_req, "success", rc == 0);
      if (result->error[0])
         cJSON_AddStringToObject(ec_req, "error", result->error);
      cJSON_AddNumberToObject(ec_req, "max_turns_limit", max_turns > 0 ? max_turns : 0);
      cJSON_AddNumberToObject(ec_req, "had_writes", -1);
      char *ec_str = cJSON_PrintUnformatted(ec_req);
      cJSON_Delete(ec_req);
      if (ec_str)
      {
         uint8_t ec_resp[4096];
         size_t ec_resp_len = 0;
         if (delegate_exit_classify_via_provider((const uint8_t *)ec_str, strlen(ec_str), ec_resp,
                                                 sizeof(ec_resp) - 1, &ec_resp_len) == 0 &&
             ec_resp_len > 0)
         {
            ec_resp[ec_resp_len] = '\0';
            cJSON *er = cJSON_Parse((const char *)ec_resp);
            cJSON *fm = er ? cJSON_GetObjectItemCaseSensitive(er, "failure_mode") : NULL;
            cJSON *ls = er ? cJSON_GetObjectItemCaseSensitive(er, "lesson") : NULL;
            cJSON *cf = er ? cJSON_GetObjectItemCaseSensitive(er, "confidence") : NULL;
            cJSON *ev = er ? cJSON_GetObjectItemCaseSensitive(er, "evidence") : NULL;
            if (cJSON_IsString(fm))
            {
               dlc.failure_mode = dl_string_to_failure_mode(fm->valuestring);
               if (cJSON_IsNumber(cf))
                  dlc.confidence = cf->valuedouble;
               if (cJSON_IsString(ls))
                  snprintf(dlc.lesson, sizeof(dlc.lesson), "%s", ls->valuestring);
               if (cJSON_IsString(ev))
                  snprintf(dlc.evidence, sizeof(dlc.evidence), "%s", ev->valuestring);
               classified_by_module = 1;
            }
            cJSON_Delete(er);
         }
         free(ec_str);
      }
   }
   if (!classified_by_module)
      classify_delegate_exit(&dlm, &dlc);
   agent_t *event_agent =
       result->agent_name[0] ? agent_find(acfg, result->agent_name) : target_agent;
   int exit_recorded = 0;
   cJSON *payload = cJSON_CreateObject();
   if (payload)
   {
      int complete =
          cJSON_AddStringToObject(payload, "role", role ? role : "") &&
          cJSON_AddStringToObject(payload, "learning_owner", "canonical_session_log") &&
          cJSON_AddStringToObject(payload, "failure_mode",
                                  dl_failure_mode_to_string(dlc.failure_mode)) &&
          cJSON_AddNumberToObject(payload, "turns", result->turns) &&
          cJSON_AddNumberToObject(payload, "tool_calls", result->tool_calls) &&
          cJSON_AddNumberToObject(payload, "confidence", dlc.confidence) &&
          cJSON_AddStringToObject(payload, "agent", result->agent_name) &&
          cJSON_AddStringToObject(payload, "provider", event_agent ? event_agent->provider : "") &&
          cJSON_AddStringToObject(payload, "model", event_agent ? event_agent->model : "");
      char *payload_json = complete ? cJSON_PrintUnformatted(payload) : NULL;
      if (payload_json)
         exit_recorded =
             db1_interaction_event_record(sid, ie_event_type_name(IE_DELEGATE_EXIT), "system",
                                          payload_json, rc == 0 ? "ok" : "error") >= 0;
      free(payload_json);
      cJSON_Delete(payload);
   }
   if (!exit_recorded)
      LOG_WARN("delegate", "delegate %s: exit event could not be persisted",
               source_ref ? source_ref : "");
   return exit_recorded ? 0 : -1;
}

/* Detect a no-op write delegate: a write role that reported success (rc==0) but
 * left its owned files / the worktree / HEAD unchanged.
 *
 * This half GATHERS THE EVIDENCE -- file snapshots, `git status`, a HEAD
 * comparison -- because all three are I/O. What the evidence means is the
 * module's (stage 18), including the benign cases where nothing changed and the
 * run was still real.
 *
 * ONE COST, STATED: the worktree and HEAD checks are now made whenever a write
 * delegate finishes, rather than only after the named paths looked unchanged.
 * The rule needs the whole picture to answer in one call, and the alternative --
 * asking the module what it would like to know next -- would put the decision's
 * shape back on this side. It is a `git status` per completed write delegate,
 * against a run that just spent seconds in a model.
 *
 * Returns 1 and fills `err` when the run is a no-op; 0 otherwise, logging the
 * benign notes the module returns. */
int delegate_detect_noop_write(int writes_allowed, int handoff_json, int rc,
                               const char named_paths[][DELEGATE_DRIFT_PATH_MAX],
                               int named_path_count, const delegate_file_snapshot_t *pre_run_files,
                               const char *pre_run_head_sha, const char *worktree_path,
                               const char *cwd, const char *deleg_id, const char *sid,
                               const char *role, char *err, size_t errsz)
{
   /* Only a successful write run can be a no-op; skip the I/O entirely
    * otherwise. This is the same narrowing the rule applies, kept here so the
    * ordinary read-only delegate pays nothing for a check that cannot fire. */
   if (!writes_allowed || rc != 0)
      return 0;

   unsigned flags = AIMEE_DELEGATES_NOOP_WRITES_ALLOWED | AIMEE_DELEGATES_NOOP_SUCCEEDED;
   if (handoff_json)
      flags |= AIMEE_DELEGATES_NOOP_HANDOFF_JSON;
   if (worktree_path && worktree_path[0])
      flags |= AIMEE_DELEGATES_NOOP_HAS_WORKTREE;
   if (pre_run_head_sha && pre_run_head_sha[0])
      flags |= AIMEE_DELEGATES_NOOP_HEAD_SNAPSHOT;

   const char *check_root =
       (worktree_path && worktree_path[0]) ? worktree_path : ((cwd && cwd[0]) ? cwd : NULL);

   if (named_path_count > 0)
   {
      const char *rel_root = check_root ? check_root : ".";
      for (int i = 0; i < named_path_count; i++)
      {
         char full[MAX_PATH_LEN];
         if (named_paths[i][0] == '/')
            snprintf(full, sizeof(full), "%s", named_paths[i]);
         else
            snprintf(full, sizeof(full), "%s/%s", rel_root, named_paths[i]);
         if (delegate_file_snapshot_changed(pre_run_files[i], delegate_file_snapshot(full)))
         {
            flags |= AIMEE_DELEGATES_NOOP_ANY_NAMED;
            break;
         }
      }
   }

   if (delegate_worktree_has_changes(check_root))
      flags |= AIMEE_DELEGATES_NOOP_WORKTREE_DIRTY;
   else if (pre_run_head_sha && pre_run_head_sha[0] && check_root &&
            delegate_head_changed(check_root, pre_run_head_sha))
      flags |= AIMEE_DELEGATES_NOOP_HEAD_ADVANCED;

   int benign = 0;
   char message[256] = "";
   int noop = delegate_noop_write_judge(flags, named_path_count, &benign, message, sizeof(message));

   if (noop)
   {
      aimee_log(LOG_WARN, "delegate", "delegate %s: no-op — role '%s' %s (session %s)", deleg_id,
                role, message[0] ? message : "produced no change", sid ? sid : "unknown");
      snprintf(err, errsz, "delegate %s: %s", role,
               message[0] ? message : "no file changes detected; result treated as incomplete");
      return 1;
   }
   if (benign && message[0])
      aimee_log(LOG_INFO, "delegate", "delegate %s: %s (session %s)", deleg_id, message,
                sid ? sid : "unknown");
   return 0;
}

/* --- Delegate worktree resolution (moved from server_compute.c) --- */
static int delegate_worktree_exclude_local_entry(const char *wt_path, const char *entry)
{
   if (!wt_path || !wt_path[0] || !entry || !entry[0])
      return -1;
   char cmd[MAX_PATH_LEN + 128];
   snprintf(cmd, sizeof(cmd), "git -C '%s' rev-parse --git-path info/exclude 2>/dev/null", wt_path);
   int rc = 0;
   char *exclude_path = run_cmd(cmd, &rc);
   if (rc != 0 || !exclude_path || !exclude_path[0])
   {
      free(exclude_path);
      return -1;
   }
   size_t n = strlen(exclude_path);
   while (n > 0 && (exclude_path[n - 1] == '\n' || exclude_path[n - 1] == '\r' ||
                    exclude_path[n - 1] == ' ' || exclude_path[n - 1] == '\t'))
      exclude_path[--n] = '\0';
   if (!exclude_path[0])
   {
      free(exclude_path);
      return -1;
   }
   FILE *f = fopen(exclude_path, "a");
   int ok = -1;
   if (f)
   {
      fprintf(f, "\n%s\n", entry);
      fclose(f);
      ok = 0;
   }
   free(exclude_path);
   return ok;
}
static void delegate_worktree_link_parent_aimee(const char *anchor, const char *git_root,
                                                const char *wt_path)
{
   if (!wt_path || !wt_path[0])
      return;
   char src[MAX_PATH_LEN] = "";
   char candidate[MAX_PATH_LEN];
   if (anchor && anchor[0] == '/')
   {
      snprintf(candidate, sizeof(candidate), "%s/aimee", anchor);
      if (access(candidate, X_OK) == 0)
         snprintf(src, sizeof(src), "%s", candidate);
   }
   if (!src[0] && git_root && git_root[0] == '/')
   {
      snprintf(candidate, sizeof(candidate), "%s/aimee", git_root);
      if (access(candidate, X_OK) == 0)
         snprintf(src, sizeof(src), "%s", candidate);
   }
   if (!src[0])
      return;
   char dst[MAX_PATH_LEN];
   snprintf(dst, sizeof(dst), "%s/aimee", wt_path);
   struct stat st;
   if (lstat(dst, &st) == 0 || errno == EEXIST)
      return;
   if (delegate_worktree_exclude_local_entry(wt_path, "/aimee") != 0)
      return;

   if (symlink(src, dst) != 0 && errno != EEXIST)
      aimee_log(LOG_WARN, "delegate", "could not link %s into delegate worktree %s: %s", src,
                wt_path, strerror(errno));
}

void delegate_resolve_worktree(const char *cwd, const char *deleg_id, const char *branch,
                               int allows_writes, int needs_worktree, delegate_worktree_t *out)
{
   memset(out, 0, sizeof(*out));

   const char *anchor = (cwd[0] == '/') ? cwd : NULL;
   char proc_cwd[MAX_PATH_LEN];
   if (!anchor && getcwd(proc_cwd, sizeof(proc_cwd)))
      anchor = proc_cwd;

   if (!anchor || git_repo_root(anchor, out->git_root, sizeof(out->git_root)) != 0)
   {
      out->git_root[0] = '\0';
      return;
   }

   if (allows_writes && !needs_worktree)
   {
      /* Foreground sole-writer write delegate: share the parent worktree.
       * Point worktree_path at the parent worktree root (so the write guard's
       * write_root covers it) and clear git_root so the apply-back and
       * sibling-cleanup paths — which key off git_root — are skipped, exactly
       * like the shared fallback below. The delegate edits the parent's live
       * tree directly. */
      char top_cmd[MAX_PATH_LEN + 64];
      snprintf(top_cmd, sizeof(top_cmd), "git -C '%s' rev-parse --show-toplevel 2>/dev/null",
               anchor);
      int top_rc = 0;
      char *top_out = run_cmd(top_cmd, &top_rc);
      if (top_rc == 0 && top_out && top_out[0])
      {
         top_out[strcspn(top_out, "\r\n")] = '\0';
         snprintf(out->worktree_path, sizeof(out->worktree_path), "%s", top_out);
      }
      else
      {
         snprintf(out->worktree_path, sizeof(out->worktree_path), "%s", anchor);
      }
      free(top_out);
      out->git_root[0] = '\0';
      out->shared = 1;
      aimee_log(LOG_INFO, "delegate", "foreground write delegate sharing parent worktree %s",
                out->worktree_path);
   }
   if (needs_worktree && is_aimee_worktree_path(anchor))
   {
      char managed_root[MAX_PATH_LEN];
      if (worktree_managed_git_root(anchor, managed_root, sizeof(managed_root)) == 0)
      {
         snprintf(out->git_root, sizeof(out->git_root), "%s", managed_root);
      }
      else
      {
         /* An aimee worktree with no managed git-root marker is a WFE per-slice
          * tree ($AIMEE_HOME/wfe-worktrees/wi_<id>): the delegate OWNS it
          * exclusively (one implement delegate per slice tree, nothing else looks
          * at it). Mark it DEDICATED, while the resolved role still controls
          * write permission and the container mount. git_root stays empty:
          * the engine reads the delegate's tree
          * directly, so apply-back/sibling-cleanup are skipped exactly as for the
          * shared case. */
         char wt_cmd[MAX_PATH_LEN + 64];
         snprintf(wt_cmd, sizeof(wt_cmd), "git -C '%s' rev-parse --show-toplevel 2>/dev/null",
                  anchor);
         int wt_rc = 0;
         char *wt_out = run_cmd(wt_cmd, &wt_rc);
         if (wt_rc == 0 && wt_out && wt_out[0])
         {
            wt_out[strcspn(wt_out, "\r\n")] = '\0';
            snprintf(out->worktree_path, sizeof(out->worktree_path), "%s", wt_out);
            out->git_root[0] = '\0';
            out->dedicated = 1;
            aimee_log(LOG_INFO, "delegate", "delegate owns dedicated worktree %s",
                      out->worktree_path);
         }
         free(wt_out);
      }
   }
   if (needs_worktree && !out->shared && out->git_root[0])
   {
      out->attempted = 1;
      /* Deterministic work-name from the delegate id so this compute path and
       * the dispatch path (cmd_agent_delegate.c) resolve to the SAME sibling
       * worktree — whichever runs second reuses the first's worktree instead of
       * spawning a second, divergent one. */
      worktree_delegate_work_name(deleg_id, out->work_name, sizeof(out->work_name));

      if (worktree_create_sibling_on_branch(out->git_root, deleg_id, out->work_name, branch,
                                            anchor) == 0)
      {
         worktree_sibling_path(out->git_root, deleg_id, out->work_name, out->worktree_path,
                               sizeof(out->worktree_path));

         if (out->worktree_path[0])
         {
            delegate_worktree_link_parent_aimee(anchor, out->git_root, out->worktree_path);
            run_cmd_set_cwd(out->worktree_path);
         }
      }
      else
      {
         aimee_log(LOG_WARN, "delegate", "could not create worktree under %s", out->git_root);
         out->git_root[0] = '\0';
      }
   }
}
