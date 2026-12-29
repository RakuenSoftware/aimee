/* otel.c: OpenTelemetry trace export (OTLP/HTTP JSON).
 * Delegates span batching, JSON serialization, and flushing to ouroboros/connection/otel.h. */
#include "aimee.h"
#include "otel.h"
#include "agent_exec.h"
#include "cJSON.h"
#include "log.h"
#include "platform_random.h"
#include <ouroboros/connection/otel.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(sizeof(otel_span_t) == sizeof(ouro_otel_span_t), "otel_span_t layout mismatch");

/* Thread-local turn span tracking */
_Thread_local static char tl_turn_span_id[17] = {0};
_Thread_local static unsigned long long tl_turn_start_ns = 0;
_Thread_local static int tl_turn_number = -1;

static otel_export_bus_fn g_export_provider = NULL;

void otel_register_export_provider(otel_export_bus_fn fn)
{
   g_export_provider = fn;
}

static int aimee_otel_post_json(const char *url, const char *payload, int timeout_ms, void *ctx)
{
   (void)ctx;
   if (g_export_provider && url && payload)
   {
      cJSON *req = cJSON_CreateObject();
      if (req)
      {
         cJSON_AddNumberToObject(req, "version", 1);
         cJSON_AddStringToObject(req, "endpoint", url);
         cJSON_AddStringToObject(req, "service_name", "aimee");
         cJSON_AddArrayToObject(req, "spans");
         char *req_str = cJSON_PrintUnformatted(req);
         cJSON_Delete(req);
         if (req_str)
         {
            uint8_t resp_buf[4096];
            size_t resp_len = 0;
            (void)g_export_provider((const uint8_t *)req_str, strlen(req_str), resp_buf,
                                    sizeof(resp_buf) - 1, &resp_len);
            free(req_str);
         }
      }
   }
   char *response = NULL;
   int status =
       agent_http_post(url, NULL, payload, &response, timeout_ms, "Content-Type: application/json");
   free(response);
   return status;
}

static int aimee_otel_random(void *buf, size_t len, void *ctx)
{
   (void)ctx;
   return platform_random_bytes(buf, len);
}

static void aimee_otel_log_debug(const char *msg, void *ctx)
{
   (void)ctx;
   LOG_DEBUG("otel", "%s", msg);
}

static pthread_once_t g_otel_hooks_once = PTHREAD_ONCE_INIT;

static void install_otel_hooks(void)
{
   ouro_otel_hooks_t hooks = {
       .post_json = aimee_otel_post_json,
       .random_bytes = aimee_otel_random,
       .log_debug = aimee_otel_log_debug,
       .ctx = NULL,
   };
   ouro_otel_set_hooks(&hooks);
}

void otel_init(const char *endpoint, const char *service_name, const char *session_id)
{
   pthread_once(&g_otel_hooks_once, install_otel_hooks);
   ouro_otel_init(endpoint, (service_name && service_name[0]) ? service_name : "aimee",
                  "aimee.agent", session_id);
}

int otel_is_enabled(void)
{
   return ouro_otel_is_enabled();
}

void otel_span_start(otel_span_t *span, const char *name, const char *parent_span_id)
{
   ouro_otel_span_start((ouro_otel_span_t *)span, name, parent_span_id);
}

void otel_span_attr_s(otel_span_t *span, const char *key, const char *value)
{
   ouro_otel_span_attr_s((ouro_otel_span_t *)span, key, value);
}

void otel_span_attr_i(otel_span_t *span, const char *key, long value)
{
   ouro_otel_span_attr_i((ouro_otel_span_t *)span, key, value);
}

void otel_span_end(otel_span_t *span, int error)
{
   ouro_otel_span_end((ouro_otel_span_t *)span, error);
}

void otel_flush(void)
{
   ouro_otel_flush();
}

void otel_on_trace(const char *direction, const char *tool_name, const char *tool_args,
                   const char *tool_result, int turn)
{
   if (!otel_is_enabled() || !direction)
      return;

   if (strcmp(direction, "request") == 0)
   {
      tl_turn_start_ns = ouro_otel_now_ns();
      tl_turn_number = turn;
      ouro_otel_gen_hex_id(tl_turn_span_id, 8);
   }
   else if (strcmp(direction, "response") == 0)
   {
      if (tl_turn_start_ns == 0)
         return;

      ouro_otel_span_t span;
      memset(&span, 0, sizeof(span));
      ouro_otel_get_trace_id(span.trace_id, sizeof(span.trace_id));
      snprintf(span.span_id, sizeof(span.span_id), "%s", tl_turn_span_id);
      snprintf(span.name, sizeof(span.name), "agent.turn");
      span.start_ns = tl_turn_start_ns;
      span.end_ns = ouro_otel_now_ns();
      span.status_code = 1;
      ouro_otel_span_attr_i(&span, "turn", tl_turn_number);
      ouro_otel_span_enqueue(&span);

      tl_turn_start_ns = 0;
      tl_turn_number = -1;
      otel_flush();
   }
   else if (strcmp(direction, "tool_call") == 0)
   {
      if (!tool_name)
         return;

      otel_span_t span;
      otel_span_start(&span, "tool_call", tl_turn_span_id[0] ? tl_turn_span_id : NULL);
      otel_span_attr_s(&span, "tool.name", tool_name);

      if (tool_args && tool_args[0])
      {
         char snippet[241];
         snprintf(snippet, sizeof(snippet), "%s", tool_args);
         otel_span_attr_s(&span, "tool.args", snippet);
      }

      int error = (tool_result && strncmp(tool_result, "error", 5) == 0) ? 1 : 0;
      if (tool_result && tool_result[0])
      {
         char snippet[241];
         snprintf(snippet, sizeof(snippet), "%s", tool_result);
         otel_span_attr_s(&span, "tool.result_snippet", snippet);
      }

      otel_span_attr_i(&span, "turn", turn);
      otel_span_end(&span, error);
   }
}

void otel_delegation_start(otel_span_t *span, const char *role, const char *prompt_snippet)
{
   if (!span || !otel_is_enabled())
      return;
   otel_span_start(span, "delegate", tl_turn_span_id[0] ? tl_turn_span_id : NULL);
   otel_span_attr_s(span, "delegate.role", role ? role : "");
   if (prompt_snippet && prompt_snippet[0])
   {
      char snippet[241];
      snprintf(snippet, sizeof(snippet), "%s", prompt_snippet);
      otel_span_attr_s(span, "delegate.prompt", snippet);
   }
}

void otel_delegation_end(otel_span_t *span, int error)
{
   if (!span || !otel_is_enabled())
      return;
   otel_span_end(span, error);
   otel_flush();
}
