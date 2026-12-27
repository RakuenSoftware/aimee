/* kb_learning_synth.c: cross-source learning candidate-generation pass.
 *
 * bundle (learning_bundle) -> canonical model IR -> proposed candidate artifacts,
 * each citing the neighbourhood evidence so judge/promote can act unchanged.
 * KB_STORE only; no DB1 access from this file. */

#include "../kb_learning_synth.h"

#include "aimee.h"
#include "cJSON.h"
#include "modules/kb/c/artifacts.h"
#include "modules/kb/c/learning_synth_ops.h"
#include "modules/learning/learning_bundle.h"
#include "log.h"
#include "kb_curator_llm.h"
#include <math.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Pull embeddable/summarisable text from an evidence artifact payload, falling
 * back through alternate keys then the whole payload (mirrors the embed worker
 * so the model sees the same text the vector was built from). */
static void synth_extract_content(const char *payload_json, char *out, size_t out_len)
{
   if (!out || out_len == 0)
      return;
   out[0] = '\0';
   if (!payload_json || !payload_json[0])
      return;

   cJSON *root = cJSON_Parse(payload_json);
   if (!root)
   {
      snprintf(out, out_len, "%s", payload_json);
      return;
   }
   static const char *const keys[] = {"content", "description", "narrative", "value", "title"};
   const char *found = NULL;
   for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++)
   {
      cJSON *it = cJSON_GetObjectItemCaseSensitive(root, keys[i]);
      if (it && cJSON_IsString(it) && it->valuestring && it->valuestring[0])
      {
         found = it->valuestring;
         break;
      }
   }
   snprintf(out, out_len, "%s", found ? found : payload_json);
   cJSON_Delete(root);
}

/* Serialise the synthesis request (role + neighbourhood + config) to JSON. */
static char *synth_build_request(const char *query, const learning_bundle_t *bundle, int max_tokens)
{
   cJSON *root = cJSON_CreateObject();
   if (!root)
      return NULL;
   cJSON_AddStringToObject(root, "role", "synthesize");

   cJSON *input = cJSON_AddObjectToObject(root, "input");
   cJSON_AddStringToObject(input, "query", query);
   cJSON *neighbours = cJSON_AddArrayToObject(input, "neighbours");

   for (int i = 0; i < bundle->count; i++)
   {
      const learning_bundle_item_t *bi = &bundle->items[i];
      kb_store_artifact_row_t row;
      char content[4096] = "";
      if (kb_store_artifact_read(bi->artifact_id, &row, NULL, 0, NULL) == 0)
         synth_extract_content(row.payload_json, content, sizeof(content));

      cJSON *n = cJSON_CreateObject();
      cJSON_AddStringToObject(n, "artifact_id", bi->artifact_id);
      cJSON_AddStringToObject(n, "kind", bi->kind);
      cJSON_AddStringToObject(n, "content", content);
      cJSON_AddNumberToObject(n, "score", bi->score);
      cJSON_AddItemToArray(neighbours, n);
   }

   cJSON *config = cJSON_AddObjectToObject(root, "config");
   cJSON_AddNumberToObject(config, "max_tokens", max_tokens > 0 ? max_tokens : 2048);

   char *str = cJSON_PrintUnformatted(root);
   cJSON_Delete(root);
   return str;
}

static const char synth_prompt[] =
    "You are a learning-synthesis assistant. The input JSON contains a seed query and a "
    "neighbourhood of related evidence drawn from MULTIPLE sources (feedback, guardrail events, "
    "session turns, run outcomes), retrieved because they are semantically close to that seed. "
    "Synthesise the durable lesson(s) this evidence JOINTLY supports — a consolidated learning "
    "the system should remember. Prefer a single strong candidate over many weak ones. "
    "Only propose a candidate when at least two of the evidence items corroborate it. "
    "Return ONLY a valid JSON object, no markdown fences, of this exact shape: "
    "{\"candidates\":[{\"kind\":\"<one of: preference, workflow, anti_pattern, mistake_pattern, "
    "synthesis>\","
    "\"payload\":{\"title\":\"short imperative summary\",\"content\":\"one-paragraph statement of "
    "the lesson\","
    "\"rationale\":\"why the evidence supports it\"},\"confidence\":0.80}]}. "
    "If the evidence does not jointly support any durable lesson, return {\"candidates\":[]}.";

static int candidate_kind(const char *kind)
{
   static const char *const kinds[] = {"preference", "workflow", "anti_pattern", "mistake_pattern",
                                       "synthesis"};
   for (size_t i = 0; kind && i < sizeof kinds / sizeof *kinds; i++)
      if (!strcmp(kind, kinds[i]))
         return 1;
   return 0;
}

int kb_learning_synth_generate(const char *query, const char *synth_cmd, const char *embed_cmd,
                               int k, int max_tokens, const char *scope_kind, const char *scope_id,
                               const char *operator_id, char proposed_ids[][37], int max_ids)
{
   if (!query || !query[0])
      return -1;
   if (synth_cmd && synth_cmd[0])
   {
      aimee_log(
          LOG_WARN, "kb.learning.synth",
          "command model execution is unsupported; configure the canonical synthesis provider");
      return -1;
   }

   learning_bundle_t bundle;
   if (learning_bundle_build(query, embed_cmd, k, &bundle) != 0)
      return -1;
   if (bundle.count == 0)
      return 0; /* nothing to synthesise from */

   char *req = synth_build_request(query, &bundle, max_tokens);
   if (!req)
      return -1;

   aimee_request_t request = {0};
   aimee_response_t response = {0};
   char error[256] = "";
   int rc = kb_curator_llm_request_init(&request, synth_prompt, req, NULL);
   free(req);
   if (!rc)
   {
      request.has_max_tokens = 1;
      request.max_tokens = max_tokens > 0 ? max_tokens : 2048;
      rc =
          kb_curator_llm_run(KB_CURATOR_STAGE_SYNTHESIZE, &request, &response, error, sizeof error);
   }
   char *resp = rc ? NULL : kb_curator_llm_text(&response, error, sizeof error);
   aimee_request_free(&request);
   aimee_response_free(&response);
   if (!resp)
   {
      aimee_log(LOG_WARN, "kb.learning.synth",
                "canonical synthesis did not return a complete authored answer");
      return -1;
   }
   cJSON *root = aimee_ir_json_parse_frame(resp, strlen(resp));
   free(resp);
   if (!cJSON_IsObject(root))
   {
      cJSON_Delete(root);
      aimee_log(LOG_WARN, "kb.learning.synth",
                "canonical synthesis returned invalid candidate JSON");
      return -1;
   }

   cJSON *status = cJSON_GetObjectItemCaseSensitive(root, "status");
   if (status && cJSON_IsString(status) && status->valuestring &&
       strcmp(status->valuestring, "ok") != 0)
   {
      aimee_log(LOG_WARN, "kb.learning.synth",
                "canonical synthesis returned a failed business result");
      cJSON_Delete(root);
      return -1;
   }

   cJSON *candidates = cJSON_GetObjectItemCaseSensitive(root, "candidates");
   if (!candidates || !cJSON_IsArray(candidates))
   {
      cJSON_Delete(root);
      return -1;
   }

   int written = 0;
   cJSON *c;
   cJSON_ArrayForEach(c, candidates)
   {
      if (!cJSON_IsObject(c))
         continue;
      cJSON *kind_j = cJSON_GetObjectItemCaseSensitive(c, "kind");
      cJSON *payload_j = cJSON_GetObjectItemCaseSensitive(c, "payload");
      if (!cJSON_IsString(kind_j) || !candidate_kind(kind_j->valuestring) ||
          !cJSON_IsObject(payload_j))
         continue;
      const char *kind = kind_j->valuestring;

      /* Honour the substrate's rejection suppression: don't re-propose a
       * candidate kind that was thumbs-downed for this scope. */
      if (kb_store_artifact_verdict_suppressed(kind, scope_id ? scope_id : ""))
      {
         aimee_log(LOG_DEBUG, "kb.learning.synth", "suppressed candidate kind=%s scope=%s", kind,
                   scope_id ? scope_id : "");
         continue;
      }

      double confidence = 0.0;
      cJSON *conf_j = cJSON_GetObjectItemCaseSensitive(c, "confidence");
      if (cJSON_IsNumber(conf_j) && isfinite(conf_j->valuedouble))
         confidence = fmax(0.0, fmin(1.0, conf_j->valuedouble));

      char *payload_str = NULL;
      if (payload_j)
         payload_str = cJSON_PrintUnformatted(payload_j);

      char id[64];
      kb_store_artifact_gen_id(id, sizeof(id));
      int wrc = kb_store_artifact_write(id, kind, "proposed", scope_kind, scope_id, operator_id,
                                        confidence, payload_str ? payload_str : "{}");
      free(payload_str);
      if (wrc != 0)
         continue;

      /* Cite every neighbourhood evidence artifact as a corroborating source so
       * the judge's distinct-source count reflects the neighbourhood. */
      for (int i = 0; i < bundle.count; i++)
         kb_store_artifact_cite(id, bundle.items[i].kind, bundle.items[i].artifact_id);

      if (proposed_ids && written < max_ids)
         snprintf(proposed_ids[written], 37, "%s", id);
      written++;

      aimee_log(LOG_DEBUG, "kb.learning.synth", "proposed candidate %s kind=%s (cited %d sources)",
                id, kind, bundle.count);
   }

   cJSON_Delete(root);
   return written;
}

int kb_learning_synth_drain(int max, const char *synth_cmd, const char *embed_cmd, int k,
                            int max_tokens)
{
   if (synth_cmd && synth_cmd[0])
   {
      aimee_log(
          LOG_WARN, "kb.learning.synth",
          "command model execution is unsupported; configure the canonical synthesis provider");
      return -1;
   }
   if (max <= 0)
      max = 16;

   char pend[64][37];
   int cap = max < 64 ? max : 64;
   int got = kb_store_synth_list_pending(pend, cap);
   if (got <= 0)
      return got < 0 ? -1 : 0;

   int processed = 0;
   for (int i = 0; i < got; i++)
   {
      kb_store_artifact_row_t row;
      if (kb_store_artifact_read(pend[i], &row, NULL, 0, NULL) != 0)
      {
         /* Evidence vanished — retire the op so the queue advances. */
         kb_store_synth_mark_done(pend[i]);
         processed++;
         continue;
      }

      char query[4096];
      synth_extract_content(row.payload_json, query, sizeof(query));

      int n = kb_learning_synth_generate(query[0] ? query : "synthesize", synth_cmd, embed_cmd, k,
                                         max_tokens, row.scope_kind, row.scope_id, "synthesis",
                                         NULL, 0);
      if (n < 0)
         kb_store_synth_mark_failed(pend[i], "synthesis failed");
      else
         kb_store_synth_mark_done(pend[i]);
      processed++;
   }
   return processed;
}
