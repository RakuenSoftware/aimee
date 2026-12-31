/* anthropic_http_tokcal.c: token estimation, calibration, context-window
 * headroom, and prompt-too-long formatting split from anthropic_http.c. */
#include "anthropic_http_tokcal.h"
#include "aimee.h"
#include "cJSON.h"
#include "session_compact.h"
#include <aimee/ir/aimee_ir.h>
#include <aimee/ir/session_event.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern int agent_declared_context_window(const agent_t *agent) __attribute__((weak));

/* Estimate compact JSON serialized length of a cJSON tree without allocating
 * or printing an intermediate string buffer (bounded depth for safety). */
static size_t estimate_cjson_bytes_depth(const cJSON *item, int depth)
{
   if (!item || depth > 64)
      return 0;
   if (cJSON_IsString(item))
      return (item->valuestring ? strlen(item->valuestring) : 0u) + 2u;
   if (cJSON_IsNumber(item))
      return 8u;
   if (cJSON_IsBool(item))
      return cJSON_IsTrue(item) ? 4u : 5u;
   if (cJSON_IsNull(item))
      return 4u;
   if (cJSON_IsArray(item))
   {
      size_t total = 2u; /* [] */
      int first = 1;
      for (const cJSON *child = item->child; child; child = child->next)
      {
         if (!first)
            total += 1u; /* , */
         first = 0;
         total += estimate_cjson_bytes_depth(child, depth + 1);
      }
      return total;
   }
   if (cJSON_IsObject(item))
   {
      size_t total = 2u; /* {} */
      int first = 1;
      for (const cJSON *child = item->child; child; child = child->next)
      {
         if (!first)
            total += 1u; /* , */
         first = 0;
         total += (child->string ? strlen(child->string) : 0u) + 3u; /* "k": */
         total += estimate_cjson_bytes_depth(child, depth + 1);
      }
      return total;
   }
   return 0;
}

/* Approximation consumes canonical messages; it never converts history through
 * another model protocol. Actual provider usage/count responses take priority. */
int messages_estimate_tokens(const aimee_request_t *request)
{
   if (!request)
      return 0;
   cJSON *messages = cJSON_CreateArray();
   if (!messages)
      return -1;
   if (request->n_system)
   {
      aimee_message_t system = {
          .role = "system", .blocks = request->system, .n_blocks = request->n_system};
      cJSON *message = aimee_ir_message_json(&system);
      if (!message || !cJSON_AddItemToArray(messages, message))
      {
         cJSON_Delete(message);
         cJSON_Delete(messages);
         return -1;
      }
   }
   for (int i = 0; i < request->n_messages; i++)
   {
      cJSON *message = aimee_ir_message_json(&request->messages[i]);
      if (!message || !cJSON_AddItemToArray(messages, message))
      {
         cJSON_Delete(message);
         cJSON_Delete(messages);
         return -1;
      }
   }
   int tokens = session_compact_estimate_tokens(messages);
   cJSON_Delete(messages);
   /* Include serialized tool schemas so requests with large tool catalogs
    * (e.g. Claude Code) trigger compaction before overflowing upstream. */
   size_t tool_chars = 0;
   for (int i = 0; i < request->n_tools; i++)
   {
      if (request->tools[i].name)
         tool_chars += strlen(request->tools[i].name);
      if (request->tools[i].description)
         tool_chars += strlen(request->tools[i].description);
      if (request->tools[i].schema)
         tool_chars += estimate_cjson_bytes_depth(request->tools[i].schema, 0);
   }
   if (tool_chars > 0)
      tokens += (int)((tool_chars + 3u) / 4u);
   return tokens;
}

#define MESSAGES_TOKCAL_SLOTS 32
typedef struct
{
   char agent_name[64];
   char model[128];
   double ratio; /* observed prompt_tokens / raw_estimate_tokens */
   int samples;
} messages_tokcal_slot_t;

static pthread_mutex_t g_tokcal_mu = PTHREAD_MUTEX_INITIALIZER;
static messages_tokcal_slot_t g_tokcal[MESSAGES_TOKCAL_SLOTS];
static int g_tokcal_next = 0;

double messages_tokcal_ratio(const agent_t *agent, int *has_samples)
{
   /* Default 4/3 factor (~3 chars/token) before any real upstream observation. */
   double ratio = 4.0 / 3.0;
   if (has_samples)
      *has_samples = 0;
   if (!agent || !agent->name[0])
      return ratio;
   pthread_mutex_lock(&g_tokcal_mu);
   for (int i = 0; i < MESSAGES_TOKCAL_SLOTS; i++)
   {
      if (g_tokcal[i].samples > 0 && strcmp(g_tokcal[i].agent_name, agent->name) == 0 &&
          strcmp(g_tokcal[i].model, agent->model) == 0)
      {
         ratio = g_tokcal[i].ratio;
         if (has_samples)
            *has_samples = 1;
         break;
      }
   }
   pthread_mutex_unlock(&g_tokcal_mu);
   return ratio;
}

void messages_tokcal_observe(const agent_t *agent, int raw_est, int actual_tokens, int is_overflow)
{
   if (!agent || !agent->name[0] || raw_est < 256 || actual_tokens < 256)
      return;
   double obs = (double)actual_tokens / (double)raw_est;
   if (obs < 0.5)
      obs = 0.5;
   if (obs > 4.0)
      obs = 4.0;
   pthread_mutex_lock(&g_tokcal_mu);
   int slot = -1;
   for (int i = 0; i < MESSAGES_TOKCAL_SLOTS; i++)
   {
      if (g_tokcal[i].samples > 0 && strcmp(g_tokcal[i].agent_name, agent->name) == 0 &&
          strcmp(g_tokcal[i].model, agent->model) == 0)
      {
         slot = i;
         break;
      }
   }
   if (slot < 0)
   {
      for (int i = 0; i < MESSAGES_TOKCAL_SLOTS; i++)
      {
         if (g_tokcal[i].samples == 0)
         {
            slot = i;
            break;
         }
      }
   }
   if (slot < 0)
   {
      slot = g_tokcal_next % MESSAGES_TOKCAL_SLOTS;
      g_tokcal_next++;
      g_tokcal[slot].samples = 0;
   }
   if (g_tokcal[slot].samples == 0)
   {
      snprintf(g_tokcal[slot].agent_name, sizeof(g_tokcal[slot].agent_name), "%s", agent->name);
      snprintf(g_tokcal[slot].model, sizeof(g_tokcal[slot].model), "%s", agent->model);
      g_tokcal[slot].ratio = obs;
      g_tokcal[slot].samples = 1;
   }
   else
   {
      double next = g_tokcal[slot].ratio * 0.7 + obs * 0.3;
      if (is_overflow && obs > next)
         next = obs;
      g_tokcal[slot].ratio = next;
      g_tokcal[slot].samples++;
   }
   pthread_mutex_unlock(&g_tokcal_mu);
}

int messages_parse_overflow_prompt_tokens(const char *body)
{
   if (!body || !body[0])
      return 0;
   cJSON *doc = cJSON_Parse(body);
   if (!doc)
      return 0;
   const cJSON *err = cJSON_GetObjectItemCaseSensitive(doc, "error");
   const cJSON *npt =
       cJSON_IsObject(err) ? cJSON_GetObjectItemCaseSensitive(err, "n_prompt_tokens") : NULL;
   int val = (cJSON_IsNumber(npt) && npt->valuedouble > 0) ? (int)npt->valuedouble : 0;
   cJSON_Delete(doc);
   return val;
}

int messages_calibrated_estimate_from_raw(int raw, const agent_t *agent)
{
   if (raw <= 0)
      return raw;
   double ratio = messages_tokcal_ratio(agent, NULL);
   double scaled = (double)raw * ratio + 0.5;
   return scaled > (double)INT_MAX ? INT_MAX : (int)scaled;
}

int messages_calibrated_estimate(const aimee_request_t *request, const agent_t *agent, int *out_raw)
{
   int raw = messages_estimate_tokens(request);
   if (out_raw)
      *out_raw = raw;
   return messages_calibrated_estimate_from_raw(raw, agent);
}

int messages_raw_context_window(const agent_t *agent)
{
   if (!agent)
      return 0;
   int ctx_window = agent->middleware.context_window;
   int (*const declared_ctx_fn)(const agent_t *) = agent_declared_context_window;
   if (ctx_window <= 0 && declared_ctx_fn)
      ctx_window = declared_ctx_fn(agent);
   return ctx_window;
}

int messages_effective_context_window(const aimee_request_t *request, const agent_t *agent)
{
   int ctx_window = messages_raw_context_window(agent);
   if (ctx_window <= 0)
      return 0;
   int reserved_out = (request && request->has_max_tokens && request->max_tokens > 0)
                          ? request->max_tokens
                          : agent->max_tokens;
   if (reserved_out > 0 && reserved_out < ctx_window / 2)
      ctx_window -= reserved_out;
   return ctx_window;
}

int messages_is_context_length_error(int status, const char *body)
{
   if (!body || !body[0])
      return 0;
   if (status != 400 && status != 413 && status != 500 && status != 502)
      return 0;
   return strstr(body, "context_length_exceeded") != NULL ||
          strstr(body, "maximum context length") != NULL ||
          strstr(body, "exceeds the available context size") != NULL ||
          strstr(body, "no room in the context") != NULL;
}

/* Reserve output-generation headroom from the model's total context window
 * when reporting or checking the maximum prompt input budget on non-Anthropic
 * backends (where input + output share one n_ctx window). Without this reserve,
 * Claude Code trims a compaction prompt to barely below n_ctx (e.g. 261977 /
 * 262144), leaving only a few hundred tokens for reasoning + summary output,
 * hitting finish=length and aborting automatic compaction. */
int messages_effective_input_max(const agent_t *agent, int max_ctx)
{
   if (max_ctx <= 0)
      return 0;
   int reserve = (agent && agent->max_tokens > 0) ? agent->max_tokens : 8192;
   if (max_ctx >= 65536 && reserve < 16384)
      reserve = 16384;
   int max_reserve = max_ctx / 4;
   if (reserve > max_reserve)
      reserve = max_reserve;
   return max_ctx - reserve;
}

void messages_format_prompt_too_long(char *out, size_t cap, const aimee_request_t *request,
                                     const agent_t *agent, const char *upstream_body)
{
   int n_tokens = messages_parse_overflow_prompt_tokens(upstream_body);
   int max_ctx = 0;
   if (upstream_body && upstream_body[0])
   {
      cJSON *doc = cJSON_Parse(upstream_body);
      if (doc)
      {
         const cJSON *err = cJSON_GetObjectItemCaseSensitive(doc, "error");
         const cJSON *nctx =
             cJSON_IsObject(err) ? cJSON_GetObjectItemCaseSensitive(err, "n_ctx") : NULL;
         if (cJSON_IsNumber(nctx) && nctx->valuedouble > 0)
            max_ctx = (int)nctx->valuedouble;
         cJSON_Delete(doc);
      }
   }
   if (max_ctx <= 0 && agent)
   {
      max_ctx = agent->middleware.context_window;
      int (*const declared_ctx_fn)(const agent_t *) = agent_declared_context_window;
      if (max_ctx <= 0 && declared_ctx_fn)
         max_ctx = declared_ctx_fn(agent);
   }
   if (n_tokens <= 0 && request)
      n_tokens = messages_calibrated_estimate(request, agent, NULL);
   int input_max = messages_effective_input_max(agent, max_ctx);
   int reported_max = (input_max > 0 && n_tokens > input_max) ? input_max : max_ctx;
   if (n_tokens > 0 && reported_max > 0)
      snprintf(out, cap, "prompt is too long: %d tokens > %d maximum", n_tokens, reported_max);
   else
      snprintf(out, cap, "prompt is too long");
}

void messages_emit_prompt_too_long_sse(server_http_sse_event_emit emit, void *ctx,
                                       const aimee_request_t *request, const agent_t *agent,
                                       const char *upstream_body)
{
   char msg[160];
   messages_format_prompt_too_long(msg, sizeof(msg), request, agent, upstream_body);
   cJSON *err_obj = cJSON_CreateObject();
   cJSON *inner = err_obj ? cJSON_AddObjectToObject(err_obj, "error") : NULL;
   if (err_obj && inner)
   {
      cJSON_AddStringToObject(err_obj, "type", "error");
      cJSON_AddStringToObject(inner, "type", "invalid_request_error");
      cJSON_AddStringToObject(inner, "message", msg);
      char *s = cJSON_PrintUnformatted(err_obj);
      cJSON_Delete(err_obj);
      if (s && emit)
         (void)emit(ctx, "error", s);
      free(s);
   }
   else
      cJSON_Delete(err_obj);
}
