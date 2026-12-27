/* server_mcp_notes_jobs.c: blast-radius preview, attempt tracking, workflow
 * storage, investigation notes, and coordinated job MCP tool handlers.
 * Included by server_mcp.c (same pattern as server_mcp_ast_grep.c). */

cJSON *tool_preview_blast_radius(cJSON *args)
{
   cJSON *jproj = cJSON_GetObjectItemCaseSensitive(args, "project");
   cJSON *jpaths = cJSON_GetObjectItemCaseSensitive(args, "paths");
   int all_projects = mcp_code_scope_all(args);
   if (all_projects != 0)
      return text_content(all_projects < 0 ? "error: scope must be 'current'"
                                           : "error: blast preview requires one project");
   const char *project = cJSON_IsString(jproj) && jproj->valuestring[0]
                             ? jproj->valuestring
                             : mcp_code_project_from_args(args);
   if (!project || !cJSON_IsArray(jpaths))
      return text_content("error: missing 'paths' or active project; pass 'project' explicitly");

   int cnt = cJSON_GetArraySize(jpaths);
   if (cnt < 1 || cnt > 100)
      return text_content("error: paths must contain 1-100 entries");

   char *paths[100];
   for (int i = 0; i < cnt; i++)
   {
      cJSON *item = cJSON_GetArrayItem(jpaths, i);
      paths[i] = cJSON_IsString(item) ? item->valuestring : "";
   }

   char *json = kb_client_index_blast_radius_preview_json(project, paths, cnt);
   cJSON *content =
       json ? text_content(json) : kb_last_result_content("knowledge service unavailable");
   free(json);
   return content;
}

cJSON *tool_record_attempt(cJSON *args)
{
   cJSON *jap = cJSON_GetObjectItemCaseSensitive(args, "approach");
   cJSON *joc = cJSON_GetObjectItemCaseSensitive(args, "outcome");
   if (!cJSON_IsString(jap) || !cJSON_IsString(joc))
      return text_content("error: missing 'approach' or 'outcome' parameter");

   cJSON *jtc = cJSON_GetObjectItemCaseSensitive(args, "task_context");
   cJSON *jls = cJSON_GetObjectItemCaseSensitive(args, "lesson");

   cJSON *val = cJSON_CreateObject();
   cJSON_AddStringToObject(val, "task_context", cJSON_IsString(jtc) ? jtc->valuestring : "");
   cJSON_AddStringToObject(val, "approach", jap->valuestring);
   cJSON_AddStringToObject(val, "outcome", joc->valuestring);
   cJSON_AddStringToObject(val, "lesson", cJSON_IsString(jls) ? jls->valuestring : "");

   char *json_val = cJSON_PrintUnformatted(val);
   cJSON_Delete(val);
   if (!json_val)
      return text_content("error: failed to serialize attempt");

   char key[64];
   static int attempt_counter = 0;
   snprintf(key, sizeof(key), "attempt:%d", ++attempt_counter);

   const char *sid = session_id();
   int rc = db1_wm_set(sid, key, json_val, "attempt", 14400);
   free(json_val);

   char buf[128];
   if (rc == 0)
      snprintf(buf, sizeof(buf), "Recorded attempt as %s", key);
   else
      snprintf(buf, sizeof(buf), "error: failed to store attempt");
   return text_content(buf);
}

cJSON *tool_list_attempts(cJSON *args)
{
   cJSON *jf = cJSON_GetObjectItemCaseSensitive(args, "filter");
   const char *filter = cJSON_IsString(jf) ? jf->valuestring : NULL;

   const char *sid = session_id();
   wm_entry_t entries[WM_MAX_RESULTS];
   int count = db1_wm_list(sid, "attempt", entries, WM_MAX_RESULTS);

   char buf[8192];
   int pos = 0;

   if (count == 0)
      pos = mcp_appendf(buf, pos, (int)sizeof(buf), "No attempts recorded this session.");
   else
   {
      pos = mcp_appendf(buf, pos, (int)sizeof(buf), "Previous attempts (%d total):\n\n", count);
      for (int i = 0; i < count && pos < (int)sizeof(buf) - 256; i++)
      {
         cJSON *v = cJSON_Parse(entries[i].value);
         if (!v)
            continue;

         cJSON *jtc = cJSON_GetObjectItemCaseSensitive(v, "task_context");
         cJSON *jap = cJSON_GetObjectItemCaseSensitive(v, "approach");
         cJSON *joc = cJSON_GetObjectItemCaseSensitive(v, "outcome");
         cJSON *jls = cJSON_GetObjectItemCaseSensitive(v, "lesson");

         const char *tc = cJSON_IsString(jtc) ? jtc->valuestring : "";
         const char *ap = cJSON_IsString(jap) ? jap->valuestring : "";
         const char *oc = cJSON_IsString(joc) ? joc->valuestring : "";
         const char *ls = cJSON_IsString(jls) ? jls->valuestring : "";

         if (filter && filter[0] && !strstr(tc, filter) && !strstr(ap, filter))
         {
            cJSON_Delete(v);
            continue;
         }

         pos +=
             snprintf(buf + pos, sizeof(buf) - (size_t)pos,
                      "- Context: %s\n  Tried: %s\n  Result: %s\n  Lesson: %s\n\n", tc, ap, oc, ls);
         cJSON_Delete(v);
      }
   }

   return text_content(buf);
}

/* --- Workflow tool handler --- */

cJSON *tool_store_workflow(cJSON *args)
{
   cJSON *request = args ? cJSON_Duplicate(args, 1) : cJSON_CreateObject();
   if (!request)
      return text_content("error: workflow owner unavailable");
   while (cJSON_HasObjectItem(request, "mode"))
      cJSON_DeleteItemFromObjectCaseSensitive(request, "mode");
   while (cJSON_HasObjectItem(request, "session_id"))
      cJSON_DeleteItemFromObjectCaseSensitive(request, "session_id");
   cJSON_AddStringToObject(request, "mode", "explicit");
   cJSON_AddStringToObject(request, "session_id", session_id());
   cJSON *result = workflow_execute(request);
   cJSON_Delete(request);
   const cJSON *output = cJSON_GetObjectItemCaseSensitive(result, "output");
   cJSON *content = text_content(cJSON_IsString(output) ? output->valuestring
                                                        : "error: workflow owner unavailable");
   cJSON_Delete(result);
   return content;
}

/* --- Note tool handlers --- */

cJSON *smcp_tool_create_note(cJSON *args)
{
   cJSON *jt = cJSON_GetObjectItemCaseSensitive(args, "title");
   cJSON *jc = cJSON_GetObjectItemCaseSensitive(args, "content");
   if (!cJSON_IsString(jt) || !cJSON_IsString(jc))
      return text_content("error: missing 'title' and/or 'content' parameters");

   cJSON *jtg = cJSON_GetObjectItemCaseSensitive(args, "tags");
   const char *tags = cJSON_IsString(jtg) ? jtg->valuestring : NULL;

   /* Shared knowledge lives behind the knowledge service; aimee-server reaches it via RPC. */
   char *json = kb_client_note_create_json(jt->valuestring, jc->valuestring, tags, session_id());
   if (!json)
      return text_content("error: knowledge service unavailable for note create");

   /* Decode the response and render the human-readable summary the
    * existing tool contract returned. */
   cJSON *resp = cJSON_Parse(json);
   free(json);
   if (!resp)
      return text_content("error: invalid response from knowledge service");

   cJSON *status = cJSON_GetObjectItemCaseSensitive(resp, "status");
   if (!cJSON_IsString(status) || strcmp(status->valuestring, "ok") != 0)
   {
      cJSON *msg = cJSON_GetObjectItemCaseSensitive(resp, "message");
      char err[256];
      snprintf(err, sizeof(err), "error: failed to create note: %s",
               cJSON_IsString(msg) ? msg->valuestring : "unknown");
      cJSON_Delete(resp);
      return text_content(err);
   }
   cJSON *note = cJSON_GetObjectItemCaseSensitive(resp, "note");
   cJSON *title = note ? cJSON_GetObjectItemCaseSensitive(note, "title") : NULL;
   cJSON *slug = note ? cJSON_GetObjectItemCaseSensitive(note, "slug") : NULL;
   cJSON *id = note ? cJSON_GetObjectItemCaseSensitive(note, "id") : NULL;
   char buf[512];
   snprintf(buf, sizeof(buf), "Note saved: **%s** (slug: %s, id: %lld)",
            cJSON_IsString(title) ? title->valuestring : "",
            cJSON_IsString(slug) ? slug->valuestring : "",
            cJSON_IsNumber(id) ? (long long)id->valuedouble : 0LL);
   cJSON_Delete(resp);
   return text_content(buf);
}

static cJSON *render_notes_response(const char *json, const char *empty_msg, int include_content)
{
   if (!json)
      return text_content("error: knowledge service unavailable for notes");
   cJSON *resp = cJSON_Parse(json);
   if (!resp)
      return text_content("error: invalid response from knowledge service");
   cJSON *status = cJSON_GetObjectItemCaseSensitive(resp, "status");
   if (!cJSON_IsString(status) || strcmp(status->valuestring, "ok") != 0)
   {
      cJSON *msg = cJSON_GetObjectItemCaseSensitive(resp, "message");
      char err[256];
      snprintf(err, sizeof(err), "error: %s",
               cJSON_IsString(msg) ? msg->valuestring : "notes lookup failed");
      cJSON_Delete(resp);
      return text_content(err);
   }
   cJSON *notes = cJSON_GetObjectItemCaseSensitive(resp, "notes");
   int count = cJSON_IsArray(notes) ? cJSON_GetArraySize(notes) : 0;
   char buf[8192];
   int pos = 0;
   if (count == 0)
      pos = mcp_appendf(buf, pos, (int)sizeof(buf), "%s", empty_msg);
   else
   {
      pos = mcp_appendf(buf, pos, (int)sizeof(buf),
                        include_content ? "Found %d note(s):\n\n" : "Investigation notes (%d):\n\n",
                        count);
      cJSON *n = NULL;
      cJSON_ArrayForEach(n, notes)
      {
         if (pos >= (int)sizeof(buf) - 1024)
            break;
         cJSON *t = cJSON_GetObjectItemCaseSensitive(n, "title");
         cJSON *tg = cJSON_GetObjectItemCaseSensitive(n, "tags");
         cJSON *u = cJSON_GetObjectItemCaseSensitive(n, "updated_at");
         cJSON *c = cJSON_GetObjectItemCaseSensitive(n, "content");
         const char *title = cJSON_IsString(t) ? t->valuestring : "";
         const char *tags = cJSON_IsString(tg) ? tg->valuestring : "";
         const char *updated = cJSON_IsString(u) ? u->valuestring : "";
         if (include_content)
         {
            const char *content = cJSON_IsString(c) ? c->valuestring : "";
            pos = mcp_appendf(buf, pos, (int)sizeof(buf),
                              "### %s\n*Tags: %s | Updated: %s*\n\n%s\n\n---\n\n", title, tags,
                              updated, content);
         }
         else
            pos = mcp_appendf(buf, pos, (int)sizeof(buf), "- **%s** [%s] (updated: %s)\n", title,
                              tags, updated);
      }
   }
   cJSON_Delete(resp);
   return text_content(buf);
}

cJSON *smcp_tool_list_notes(cJSON *args)
{
   cJSON *jtg = cJSON_GetObjectItemCaseSensitive(args, "tag");
   cJSON *jlm = cJSON_GetObjectItemCaseSensitive(args, "limit");
   const char *tag = cJSON_IsString(jtg) ? jtg->valuestring : NULL;
   int limit = cJSON_IsNumber(jlm) ? jlm->valueint : 20;

   char *json = kb_client_note_list_json(tag, limit);
   cJSON *out = render_notes_response(json, "No investigation notes found.", 0);
   free(json);
   return out;
}

cJSON *smcp_tool_search_notes(cJSON *args)
{
   cJSON *jq = cJSON_GetObjectItemCaseSensitive(args, "query");
   if (!cJSON_IsString(jq))
      return text_content("error: missing 'query' parameter");

   char *json = kb_client_note_search_json(jq->valuestring, 10);
   char empty[256];
   snprintf(empty, sizeof(empty), "No notes matching '%s'.", jq->valuestring);
   cJSON *out = render_notes_response(json, empty, 1);
   free(json);
   return out;
}

/* --- Coordinated job tools --- */

cJSON *tool_job_start(cJSON *args)
{
   cJSON *jp = cJSON_GetObjectItemCaseSensitive(args, "plan_id");
   if (!cJSON_IsNumber(jp))
      return text_content("error: missing 'plan_id' parameter");

   int plan_id = jp->valueint;
   cJSON *jmc = cJSON_GetObjectItemCaseSensitive(args, "max_concurrent");
   int max_concurrent = cJSON_IsNumber(jmc) ? jmc->valueint : DB1_COORD_DEFAULT_PAR;

   /* Load plan steps */
   plan_t plan;
   if (db1_execution_plan_get(plan_id, &plan) != 0)
      return text_content("error: plan not found");

   int job_id = db1_coord_job_create(plan_id, max_concurrent);
   if (job_id < 0)
      return text_content("error: failed to create job");
   if (server_coord_owner_save(job_id) != 0)
   {
      db1_coord_job_cancel(job_id);
      return text_content("error: failed to record the job's owner");
   }

   int added = 0;
   for (int i = 0; i < plan.step_count; i++)
   {
      if (db1_coord_job_add_task(job_id, plan.steps[i].id, "[]", "", NULL, "", "engineer") > 0)
         added++;
   }

   char buf[256];
   snprintf(buf, sizeof(buf), "Created job #%d from plan #%d: %d tasks, max %d concurrent", job_id,
            plan_id, added, max_concurrent);
   return text_content(buf);
}

cJSON *tool_job_status(cJSON *args)
{
   cJSON *jid = cJSON_GetObjectItemCaseSensitive(args, "job_id");
   if (!cJSON_IsNumber(jid))
      return text_content("error: missing 'job_id' parameter");
   int job_id = jid->valueint;
   db1_coord_job_t job;
   if (db1_coord_job_get(job_id, &job) != 0)
      return text_content("error: job not found");
   db1_coord_task_t tasks[DB1_COORD_MAX_TASKS];
   int count = db1_coord_job_list_tasks(job_id, tasks, DB1_COORD_MAX_TASKS);
   agent_config_t agent_cfg;
   agent_config_t *agent_cfg_ptr = NULL;
   memset(&agent_cfg, 0, sizeof(agent_cfg));
   if (agent_load_config(&agent_cfg) == 0)
      agent_cfg_ptr = &agent_cfg;
   delegate_economics_report_t econ;
   delegate_economics_build_report(&job, tasks, count, agent_cfg_ptr, &econ);
   delegate_patch_report_t patches;
   delegate_patch_coordinator_build_report(&job, tasks, count, &patches);
   char buf[8192];
   int pos = 0;
   pos = mcp_appendf(buf, pos, (int)sizeof(buf),
                     "Job #%d (plan #%d): **%s**\n\n"
                     "| Metric | Value |\n|---|---|\n"
                     "| Max concurrent | %d |\n| Total tasks | %d |\n| Done | %d |\n"
                     "| Running | %d |\n| Failed | %d |\n| Pending | %d |\n",
                     job.id, job.plan_id, job.status, job.max_concurrent, job.total_tasks,
                     job.done_tasks, job.running_tasks, job.failed_tasks,
                     job.total_tasks - job.done_tasks - job.failed_tasks - job.running_tasks);
   pos += snprintf(
       buf + pos, sizeof(buf) - (size_t)pos,
       "\n### Delegation report\n\n"
       "| Metric | Value |\n|---|---|\n"
       "| Cost model | %s |\n| Delegates | %d total, %d tier-0, %d tier-1, %d tier-2, %d tier-3, "
       "%d unknown |\n"
       "| Delegate tokens estimated | %d%s |\n| Supervisor prompt tokens estimated | %d |\n"
       "| Focused tests run by delegates | %d/%d |\n| Structured handoffs valid | %d/%d |\n"
       "| Invalid handoffs | %d |\n| Manual integration events | %d |\n"
       "| Reviewer blocking findings | %d |\n| Supervisor work remaining | %d decisions |\n"
       "| Verdict | %s |\n| Recommendation | %s |\n",
       econ.cost_model_label, econ.delegate_count, econ.tier_counts[0], econ.tier_counts[1],
       econ.tier_counts[2], econ.tier_counts[3], econ.unknown_tier_count,
       econ.delegate_tokens_estimated, econ.tokenized_delegate_results == 0 ? " (unavailable)" : "",
       econ.supervisor_prompt_tokens_estimated, econ.delegates_with_focused_tests,
       econ.delegate_count, econ.valid_handoffs, econ.handoff_count, econ.invalid_handoffs,
       econ.manual_integration_events, econ.reviewer_findings_blocking,
       econ.supervisor_actions_required, econ.verdict_label, econ.recommendation);
   char patch_brief[1024];
   pos = mcp_appendf(buf, pos, (int)sizeof(buf), "\n### Patch coordinator\n\n```text\n%s\n```\n",
                     delegate_patch_coordinator_brief(&patches, patch_brief, sizeof(patch_brief)));
   if (count > 0)
   {
      pos = mcp_appendf(buf, pos, (int)sizeof(buf),
                        "\n### Tasks\n\n| ID | Status | Patch | Delegate | Step | Files |\n"
                        "|---|---|---|---|---|---|\n");
      for (int i = 0; i < count && pos < (int)sizeof(buf) - 256; i++)
      {
         const char *patch = "-";
         if (i < patches.task_count && patches.tasks[i].patch_state[0])
            patch = patches.tasks[i].patch_state;
         pos = mcp_appendf(buf, pos, (int)sizeof(buf), "| %d | %s | %s | %s | %d | %s |\n",
                           tasks[i].id, tasks[i].status, patch,
                           tasks[i].claimed_by[0] ? tasks[i].claimed_by : "-", tasks[i].step_id,
                           (tasks[i].files[0] && strcmp(tasks[i].files, "[]") != 0) ? tasks[i].files
                                                                                    : "-");
      }
   }
   return text_content(buf);
}
