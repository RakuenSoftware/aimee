/* agent_tools_workflow_handlers.c: notes, background process, rules, learning,
 * clarify, and diagnose tool dispatch handlers split out of
 * agent_tools_dispatch.c. */
#include "aimee.h"
#include <aimee/tools/agent_tools.h>
#include "agent_tools_internal.h"
#include "process_mgr.h"
#include "db1_client/db1.h"
#include "kb_client.h"
#include "notes.h"
#include "log.h"
#include "cJSON.h"

char *td_create_note(cJSON *args, const char *name, const char *dispatch_cwd,
                     const char *dispatch_sid, int timeout_ms)
{
   char *result = NULL;
   cJSON *t = cJSON_GetObjectItem(args, "title");
   cJSON *c = cJSON_GetObjectItem(args, "content");
   cJSON *tg = cJSON_GetObjectItem(args, "tags");
   if (!t || !cJSON_IsString(t) || !c || !cJSON_IsString(c))
      result = safe_strdup("error: missing 'title' or 'content' parameter");
   else
      result = tool_create_note(t->valuestring, c->valuestring,
                                (tg && cJSON_IsString(tg)) ? tg->valuestring : NULL);

   return result;
}

char *td_list_notes(cJSON *args, const char *name, const char *dispatch_cwd,
                    const char *dispatch_sid, int timeout_ms)
{
   char *result = NULL;
   cJSON *tg = cJSON_GetObjectItem(args, "tag");
   cJSON *lm = cJSON_GetObjectItem(args, "limit");
   result = tool_list_notes((tg && cJSON_IsString(tg)) ? tg->valuestring : NULL,
                            (lm && cJSON_IsNumber(lm)) ? lm->valueint : 20);

   return result;
}

char *td_search_notes(cJSON *args, const char *name, const char *dispatch_cwd,
                      const char *dispatch_sid, int timeout_ms)
{
   char *result = NULL;
   cJSON *q = cJSON_GetObjectItem(args, "query");
   if (!q || !cJSON_IsString(q))
      result = safe_strdup("error: missing 'query' parameter");
   else
      result = tool_search_notes(q->valuestring);

   return result;
}

char *td_run_background_process(cJSON *args, const char *name, const char *dispatch_cwd,
                                const char *dispatch_sid, int timeout_ms)
{
   char *result = NULL;
   cJSON *cmd = cJSON_GetObjectItem(args, "command");
   cJSON *cwd = cJSON_GetObjectItem(args, "cwd");
   if (!cmd || !cJSON_IsString(cmd))
   {
      result = safe_strdup("error: missing 'command' parameter");
   }
   else if (agent_tools_parent_write_guard_root())
   {
      result = safe_strdup(
          "error: background processes are blocked while the parent worktree is read-only");
   }
   else
   {
      char errbuf[256] = "";
      int id = proc_start(cmd->valuestring, (cwd && cJSON_IsString(cwd)) ? cwd->valuestring : NULL,
                          errbuf, sizeof(errbuf));
      if (id < 0)
      {
         result = safe_strdup(errbuf[0] ? errbuf : "error: proc_start failed");
      }
      else
      {
         char buf[64];
         snprintf(buf, sizeof(buf), "{\"id\":%d,\"status\":\"started\"}", id);
         result = safe_strdup(buf);
      }
   }

   return result;
}

char *td_get_background_output(cJSON *args, const char *name, const char *dispatch_cwd,
                               const char *dispatch_sid, int timeout_ms)
{
   char *result = NULL;
   cJSON *jid = cJSON_GetObjectItem(args, "id");
   cJSON *jtail = cJSON_GetObjectItem(args, "tail_lines");
   if (!jid || !cJSON_IsNumber(jid))
   {
      result = safe_strdup("error: missing 'id' parameter");
   }
   else
   {
      int id = jid->valueint;
      int tail = (jtail && cJSON_IsNumber(jtail)) ? jtail->valueint : 50;
      char *out = malloc(131072);
      if (!out)
      {
         result = safe_strdup("error: out of memory");
      }
      else
      {
         proc_get_output(id, tail, out, 131072);
         result = out;
      }
   }

   return result;
}

char *td_kill_background_process(cJSON *args, const char *name, const char *dispatch_cwd,
                                 const char *dispatch_sid, int timeout_ms)
{
   char *result = NULL;
   cJSON *jid = cJSON_GetObjectItem(args, "id");
   if (!jid || !cJSON_IsNumber(jid))
   {
      result = safe_strdup("error: missing 'id' parameter");
   }
   else
   {
      int id = jid->valueint;
      if (proc_kill(id) == 0)
      {
         char buf[64];
         snprintf(buf, sizeof(buf), "{\"id\":%d,\"status\":\"killed\"}", id);
         result = safe_strdup(buf);
      }
      else
      {
         char buf[64];
         snprintf(buf, sizeof(buf), "error: process id %d not found or already exited", id);
         result = safe_strdup(buf);
      }
   }

   return result;
}

char *td_list_background_processes(cJSON *args, const char *name, const char *dispatch_cwd,
                                   const char *dispatch_sid, int timeout_ms)
{
   char *result = NULL;
   char *out = malloc(32768);
   if (!out)
      result = safe_strdup("[]");
   else
   {
      proc_list(out, 32768);
      result = out;
   }

   return result;
}

char *td_rules_propose(cJSON *args, const char *name, const char *dispatch_cwd,
                       const char *dispatch_sid, int timeout_ms)
{
   char *result = NULL;
   cJSON *jtext = cJSON_GetObjectItem(args, "text");
   cJSON *jreason = cJSON_GetObjectItem(args, "reason");
   if (!jtext || !cJSON_IsString(jtext) || !jtext->valuestring[0])
   {
      result = safe_strdup("error: missing or empty 'text' parameter");
   }
   else
   {
      const char *reason = (jreason && cJSON_IsString(jreason)) ? jreason->valuestring : "";
      int id = kb_client_collab_rules_propose(jtext->valuestring, reason, "agent");
      if (id >= 0)
      {
         char buf[128];
         snprintf(buf, sizeof(buf),
                  "{\"id\":%d,\"status\":\"proposed\",\"message\":"
                  "\"Rule proposed. Awaiting human approval.\"}",
                  id);
         result = safe_strdup(buf);
      }
      else
      {
         result = safe_strdup("error: could not propose rule");
      }
   }

   return result;
}

char *td_rules_list(cJSON *args, const char *name, const char *dispatch_cwd,
                    const char *dispatch_sid, int timeout_ms)
{
   char *result = NULL;
   char *json = kb_client_collab_rules_list_active_json();
   result = json ? json : safe_strdup("{\"epoch\":0,\"rules\":[]}");

   return result;
}

char *td_learning_propose(cJSON *args, const char *name, const char *dispatch_cwd,
                          const char *dispatch_sid, int timeout_ms)
{
   char *result = NULL;
   cJSON *jsig = cJSON_GetObjectItem(args, "signal_type");
   if (!jsig || !cJSON_IsString(jsig) || !jsig->valuestring[0])
   {
      result = safe_strdup("error: missing 'signal_type' parameter");
   }
   else
   {
      char *envelope = kb_client_learning_propose_signal_json(args);
      cJSON *resp = envelope ? cJSON_Parse(envelope) : NULL;
      free(envelope);
      cJSON *status = resp ? cJSON_GetObjectItemCaseSensitive(resp, "status") : NULL;
      if (cJSON_IsString(status) && strcmp(status->valuestring, "ok") == 0)
      {
         cJSON *dispatch = cJSON_GetObjectItemCaseSensitive(resp, "dispatch");
         if (cJSON_IsObject(dispatch))
         {
            cJSON *detached = cJSON_DetachItemViaPointer(resp, dispatch);
            result = detached ? cJSON_PrintUnformatted(detached) : safe_strdup("{}");
            cJSON_Delete(detached);
         }
         else
         {
            result = safe_strdup("{\"signal_id\":0}");
         }
      }
      else
      {
         result = safe_strdup("error: failed to record learning signal");
      }
      cJSON_Delete(resp);
   }

   return result;
}

char *td_learning_review(cJSON *args, const char *name, const char *dispatch_cwd,
                         const char *dispatch_sid, int timeout_ms)
{
   char *result = NULL;
   const char *state = "pending";
   const char *sink = NULL;
   int limit = 20;
   cJSON *item = cJSON_GetObjectItem(args, "state");
   if (cJSON_IsString(item) && item->valuestring[0])
      state = item->valuestring;
   item = cJSON_GetObjectItem(args, "sink");
   if (cJSON_IsString(item) && item->valuestring[0])
      sink = item->valuestring;
   item = cJSON_GetObjectItem(args, "limit");
   if (cJSON_IsNumber(item) && item->valueint > 0)
      limit = item->valueint;

   char *json = kb_client_learning_list_proposals_json(state, sink, limit);
   cJSON *resp = json ? cJSON_Parse(json) : NULL;
   free(json);
   if (!resp)
   {
      result = safe_strdup("error: failed to list learning proposals");
   }
   else
   {
      cJSON *proposals = cJSON_GetObjectItemCaseSensitive(resp, "proposals");
      if (cJSON_IsArray(proposals))
      {
         cJSON *detached = cJSON_DetachItemViaPointer(resp, proposals);
         result = detached ? cJSON_PrintUnformatted(detached) : safe_strdup("[]");
         cJSON_Delete(detached);
      }
      else
      {
         result = safe_strdup("[]");
      }
      cJSON_Delete(resp);
   }

   return result;
}

char *td_clarify_start(cJSON *args, const char *name, const char *dispatch_cwd,
                       const char *dispatch_sid, int timeout_ms)
{
   char *result = NULL;
   cJSON *jdesc = cJSON_GetObjectItem(args, "description");
   if (!jdesc || !cJSON_IsString(jdesc) || !jdesc->valuestring[0])
   {
      result = safe_strdup("error: missing or empty 'description' parameter");
   }
   else
   {
      if (!config_present() || !db1_store_ready())
         result = safe_strdup("error: server storage unavailable");
      else
      {
         clarify_session_t s;
         int id = db1_clarify_start(jdesc->valuestring, &s);
         if (id < 0)
            result = safe_strdup("error: could not start clarification session");
         else
         {
            char *json = db1_clarify_to_json(&s);
            result = json ? json : safe_strdup("{\"error\":\"serialisation failed\"}");
         }
      }
   }

   return result;
}

char *td_clarify_answer(cJSON *args, const char *name, const char *dispatch_cwd,
                        const char *dispatch_sid, int timeout_ms)
{
   char *result = NULL;
   cJSON *jid = cJSON_GetObjectItem(args, "session_id");
   cJSON *jans = cJSON_GetObjectItem(args, "answer");
   int sid = (jid && cJSON_IsNumber(jid)) ? jid->valueint : -1;
   if (sid < 1 || !jans || !cJSON_IsString(jans) || !jans->valuestring[0])
   {
      result = safe_strdup("error: require positive 'session_id' and non-empty 'answer'");
   }
   else
   {
      if (!config_present() || !db1_store_ready())
         result = safe_strdup("error: server storage unavailable");
      else
      {
         clarify_session_t s;
         int rc = db1_clarify_answer(sid, jans->valuestring, &s);
         if (rc != 0)
            result = safe_strdup("error: could not record answer — session not found or not open");
         else
         {
            char *json = db1_clarify_to_json(&s);
            result = json ? json : safe_strdup("{\"error\":\"serialisation failed\"}");
         }
      }
   }

   return result;
}

char *td_diagnose_start(cJSON *args, const char *name, const char *dispatch_cwd,
                        const char *dispatch_sid, int timeout_ms)
{
   char *result = NULL;
   cJSON *jsym = cJSON_GetObjectItem(args, "symptom");
   if (!jsym || !cJSON_IsString(jsym) || !jsym->valuestring[0])
   {
      result = safe_strdup("error: missing or empty 'symptom' parameter");
   }
   else
   {
      if (!config_present() || !db1_store_ready())
         result = safe_strdup("error: server storage unavailable");
      else
      {
         int id = db1_diagnose_start(jsym->valuestring);
         if (id < 0)
            result = safe_strdup("error: could not start diagnosis");
         else
         {
            char buf[96];
            snprintf(buf, sizeof(buf), "{\"diagnosis_id\":%d,\"status\":\"active\"}", id);
            result = safe_strdup(buf);
         }
      }
   }

   return result;
}

char *td_diagnose_observe(cJSON *args, const char *name, const char *dispatch_cwd,
                          const char *dispatch_sid, int timeout_ms)
{
   char *result = NULL;
   cJSON *jid = cJSON_GetObjectItem(args, "diagnosis_id");
   cJSON *jcontent = cJSON_GetObjectItem(args, "content");
   cJSON *jsource = cJSON_GetObjectItem(args, "source");
   int diag_id = (jid && cJSON_IsNumber(jid)) ? jid->valueint : -1;
   if (diag_id < 1 || !jcontent || !cJSON_IsString(jcontent) || !jcontent->valuestring[0])
   {
      result = safe_strdup("error: require positive 'diagnosis_id' and non-empty 'content'");
   }
   else
   {
      if (!config_present() || !db1_store_ready())
         result = safe_strdup("error: server storage unavailable");
      else
      {
         int id;
         if (strcmp(name, "diagnose_observe") == 0)
         {
            const char *src = (jsource && cJSON_IsString(jsource)) ? jsource->valuestring : "";
            id = db1_diagnose_add_observation(diag_id, jcontent->valuestring, src);
         }
         else
         {
            id = db1_diagnose_add_hypothesis(diag_id, jcontent->valuestring);
         }
         if (id < 0)
            result = safe_strdup("error: could not record item");
         else
         {
            char buf[96];
            snprintf(buf, sizeof(buf), "{\"item_id\":%d}", id);
            result = safe_strdup(buf);
         }
      }
   }

   return result;
}

char *td_diagnose_evidence(cJSON *args, const char *name, const char *dispatch_cwd,
                           const char *dispatch_sid, int timeout_ms)
{
   char *result = NULL;
   cJSON *jid = cJSON_GetObjectItem(args, "diagnosis_id");
   cJSON *jhid = cJSON_GetObjectItem(args, "hypothesis_id");
   cJSON *jstance = cJSON_GetObjectItem(args, "stance");
   cJSON *jcontent = cJSON_GetObjectItem(args, "content");
   cJSON *jrank = cJSON_GetObjectItem(args, "rank");
   cJSON *jsource = cJSON_GetObjectItem(args, "source");
   int diag_id = (jid && cJSON_IsNumber(jid)) ? jid->valueint : -1;
   int hyp_id = (jhid && cJSON_IsNumber(jhid)) ? jhid->valueint : -1;
   const char *stance = (jstance && cJSON_IsString(jstance)) ? jstance->valuestring : "";
   if (diag_id < 1 || hyp_id < 1 || !jcontent || !cJSON_IsString(jcontent) ||
       !jcontent->valuestring[0] || !stance[0])
   {
      result = safe_strdup(
          "error: require positive ids, non-empty content, and stance ('for'|'against')");
   }
   else
   {
      const char *kind = (strcmp(stance, "for") == 0)       ? "evidence_for"
                         : (strcmp(stance, "against") == 0) ? "evidence_against"
                                                            : NULL;
      if (!kind)
      {
         result = safe_strdup("error: stance must be 'for' or 'against'");
      }
      else
      {
         int rank = DIAG_RANK_CODE;
         if (jrank && cJSON_IsString(jrank))
         {
            const char *r = jrank->valuestring;
            if (strcmp(r, "direct") == 0)
               rank = DIAG_RANK_DIRECT;
            else if (strcmp(r, "log") == 0 || strcmp(r, "metric") == 0)
               rank = DIAG_RANK_LOG;
            else if (strcmp(r, "code") == 0)
               rank = DIAG_RANK_CODE;
            else if (strcmp(r, "speculation") == 0)
               rank = DIAG_RANK_SPECULATION;
         }
         const char *src = (jsource && cJSON_IsString(jsource)) ? jsource->valuestring : "";
         if (!config_present() || !db1_store_ready())
            result = safe_strdup("error: server storage unavailable");
         else
         {
            int id =
                db1_diagnose_add_evidence(diag_id, hyp_id, kind, jcontent->valuestring, src, rank);
            if (id < 0)
               result = safe_strdup("error: could not record evidence");
            else
            {
               char buf[96];
               snprintf(buf, sizeof(buf), "{\"item_id\":%d}", id);
               result = safe_strdup(buf);
            }
         }
      }
   }

   return result;
}

char *td_diagnose_status(cJSON *args, const char *name, const char *dispatch_cwd,
                         const char *dispatch_sid, int timeout_ms)
{
   char *result = NULL;
   cJSON *jid = cJSON_GetObjectItem(args, "diagnosis_id");
   int diag_id = (jid && cJSON_IsNumber(jid)) ? jid->valueint : -1;
   if (diag_id < 1)
   {
      result = safe_strdup("error: require positive 'diagnosis_id'");
   }
   else
   {
      if (!config_present() || !db1_store_ready())
         result = safe_strdup("error: server storage unavailable");
      else
      {
         char *json = db1_diagnose_json_full(diag_id);
         if (!json)
            result = safe_strdup("error: diagnosis not found");
         else
            result = json;
      }
   }

   return result;
}
