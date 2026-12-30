#include "server_responses_stream.h"
#include "wire_fence.h"
#include <aimee/ir/session_event.h>
#include "cJSON.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *frames;
static int http_status = 200, fail_persistence, persistence_calls, deltas, done;
static aimee_ir_response_builder_t durable;
int aimee_ir_session_emit(const aimee_session_event_t *event)
{
   assert(event->kind == AIMEE_SESSION_DELTA && !strcmp(event->message_id, "client"));
   if (++persistence_calls == fail_persistence)
      return -1;
   return aimee_ir_response_builder_apply(&durable, event->delta);
}
static void chat_emit(void *context, const char *json)
{
   int *count = context;
   cJSON *value = cJSON_Parse(json);
   assert(value);
   cJSON_Delete(value);
   (*count)++;
}
typedef struct
{
   char buf[4096];
   size_t len;
   int count;
} chat_capture_t;
static void chat_capture_emit(void *context, const char *json)
{
   chat_capture_t *cap = context;
   cJSON *value = cJSON_Parse(json);
   assert(value);
   cJSON_Delete(value);
   size_t n = strlen(json);
   if (cap->len + n + 2 < sizeof cap->buf)
   {
      memcpy(cap->buf + cap->len, json, n);
      cap->len += n;
      cap->buf[cap->len++] = '\n';
      cap->buf[cap->len] = '\0';
   }
   cap->count++;
}
typedef struct
{
   char buf[8192];
   size_t len;
   int count;
} resp_capture_t;
static void resp_capture_emit(void *context, const char *name, const char *json)
{
   resp_capture_t *cap = context;
   cJSON *value = cJSON_Parse(json);
   assert(value);
   const char *ty = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(value, "type"));
   assert(ty && strcmp(ty, name) == 0);
   cJSON_Delete(value);
   int wrote = snprintf(cap->buf + cap->len, sizeof cap->buf - cap->len, "%s:%s\n", name, json);
   if (wrote > 0 && cap->len + (size_t)wrote < sizeof cap->buf)
      cap->len += (size_t)wrote;
   cap->count++;
}
static void emit(void *context, const char *name, const char *json)
{
   (void)context;
   cJSON *value = cJSON_Parse(json);
   assert(value);
   cJSON_Delete(value);
   if (strstr(name, ".delta"))
      deltas++;
   if (strstr(name, ".done") || !strcmp(name, "response.completed"))
      done++;
}
int wire_fence_post_stream(const char *url, const char *auth, const void *body, size_t length,
                           wire_fence_stream_cb callback, void *context, int timeout_ms,
                           const char *headers, const char *provider, const char *model,
                           wire_fence_route_t route)
{
   (void)url;
   (void)auth;
   (void)body;
   (void)length;
   (void)timeout_ms;
   (void)headers;
   (void)provider;
   (void)model;
   if (route == WIRE_FENCE_OPENAI_RESPONSES && strstr(frames, "response.output_text.delta"))
   {
      for (size_t i = 0; frames[i]; i++)
      {
         if (callback(frames + i, 1, context))
            return -1;
         /* The first text delta must be visible before any terminal provider bytes. */
         if (!strncmp(frames + i + 1, "event: response.completed", 25))
            assert(deltas == 1 && done == 0);
      }
      return http_status;
   }
   assert(route == WIRE_FENCE_OPENAI_CHAT || route == WIRE_FENCE_ANTHROPIC_MESSAGES ||
          route == WIRE_FENCE_OPENAI_RESPONSES);
   for (size_t i = 0; frames[i]; i++)
   {
      if (callback(frames + i, 1, context))
         return -1;
   }
   return http_status;
}
#define LIVE                                                                                       \
   "event: response.output_item.added\r\ndata: "                                                   \
   "{\"output_index\":0,\"item\":{\"id\":\"m\",\"type\":\"message\"}}\r\n\r\nevent: "              \
   "response.output_text.delta\ndata: "                                                            \
   "{\"output_index\":0,\"content_index\":0,\"item_id\":\"m\",\"delta\":\"hello\"}\n\n"
#define TERMINAL                                                                                   \
   "event: response.completed\ndata: "                                                             \
   "{\"response\":{\"output\":[{\"id\":\"m\",\"type\":\"message\",\"content\":[{\"type\":"         \
   "\"output_text\",\"text\":\"hello\"}]}]}}\n\n"
static void attempt(const char *input, int expected, int persistence_failure)
{
   aimee_ir_response_builder_free(&durable);
   deltas = done = persistence_calls = 0;
   frames = input;
   fail_persistence = persistence_failure;
   aimee_response_t response = {0};
   server_responses_stream_t stream = {.frontend =
                                           aimee_responses_frontend_new("client", "model", 1),
                                       .emit = emit,
                                       .message_id = "client"};
   assert(stream.frontend);
   int status = server_responses_stream_post(&stream, "url", "auth", "{}", 2, "", "provider",
                                             "model", 100, &response);
   assert(status == expected && stream.used && !done);
   if (expected == 200)
   {
      assert(!strcmp(response.content[0].text, "hello"));
      assert(!aimee_responses_frontend_matches(stream.frontend, &response));
      assert(!aimee_responses_frontend_complete(stream.frontend, &response, emit, NULL));
      assert(done == 4);
   }
   else
      assert(!response.content);
   assert(server_responses_stream_post(&stream, "url", "auth", "{}", 2, "", "provider", "model",
                                       100, &response) < 0);
   aimee_responses_frontend_free(stream.frontend);
   aimee_response_free(&response);
}
int main(void)
{
   attempt(LIVE TERMINAL, 200, 0);
   attempt(LIVE TERMINAL "data: [DONE]\n\n", 200, 0);
   attempt(LIVE, -1, 0);
   attempt(LIVE "event: response.completed\ndata: {}", -1, 0);
   attempt(LIVE TERMINAL "data: {}\n\n", -1, 0);
   attempt(LIVE TERMINAL, -1, 1);
   attempt(LIVE TERMINAL, -1, 3);
   http_status = 503;
   attempt("", 503, 0);
   attempt("data: {}\n\n", -1, 0);
   aimee_ir_response_builder_free(&durable);

   /* Verify live OpenAI Chat SSE streaming emits reasoning + text chunks incrementally. */
   http_status = 200;
   frames =
       "data: {\"id\":\"c1\",\"choices\":[{\"index\":0,\"delta\":{\"reasoning_content\":\"think\"},"
       "\"finish_reason\":null}]}\n\n"
       "data: {\"id\":\"c1\",\"choices\":[{\"index\":0,\"delta\":{\"content\":\"hi\"},"
       "\"finish_reason\":null}]}\n\n"
       "data: {\"id\":\"c1\",\"choices\":[{\"index\":0,\"delta\":{},"
       "\"finish_reason\":\"stop\"}]}\n\n"
       "data: [DONE]\n\n";
   int chat_frames = 0;
   server_chat_stream_t cstream;
   aimee_response_t cresp = {0};
   server_chat_stream_init(&cstream, chat_emit, &chat_frames, "chatcmpl-1", "test-model", 1);
   assert(server_chat_stream_post(&cstream, AIMEE_WIRE_OPENAI_CHAT, "url", "auth", "{}", 2, "",
                                  "provider", "model", 100, &cresp) == 200);
   assert(cstream.used && cstream.streamed && chat_frames == 3);
   assert(server_chat_stream_emit_terminal(&cstream, &cresp) == 0 && chat_frames == 4);
   aimee_response_free(&cresp);

   /* Verify Anthropic SSE upstream streams live to OpenAI Chat SSE chunks. */
   chat_frames = 0;
   frames = "event: message_start\ndata: {\"type\":\"message_start\",\"message\":{\"id\":\"m1\","
            "\"role\":\"assistant\",\"usage\":{\"input_tokens\":5,\"output_tokens\":0}}}\n\n"
            "event: content_block_start\ndata: {\"type\":\"content_block_start\",\"index\":0,"
            "\"content_block\":{\"type\":\"text\",\"text\":\"\"}}\n\n"
            "event: content_block_delta\ndata: {\"type\":\"content_block_delta\",\"index\":0,"
            "\"delta\":{\"type\":\"text_delta\",\"text\":\"hello\"}}\n\n"
            "event: content_block_stop\ndata: {\"type\":\"content_block_stop\",\"index\":0}\n\n"
            "event: message_delta\ndata: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":"
            "\"end_turn\"},\"usage\":{\"output_tokens\":2}}\n\n"
            "event: message_stop\ndata: {\"type\":\"message_stop\"}\n\n";
   server_chat_stream_init(&cstream, chat_emit, &chat_frames, "chatcmpl-2", "test-model", 1);
   assert(server_chat_stream_post(&cstream, AIMEE_WIRE_ANTHROPIC, "url", "auth", "{}", 2, "",
                                  "anthropic", "claude", 100, &cresp) == 200);
   assert(cstream.used && cstream.streamed && chat_frames == 2);
   assert(server_chat_stream_emit_terminal(&cstream, &cresp) == 0 && chat_frames == 3);
   aimee_response_free(&cresp);

   /* Verify Responses SSE upstream handles added->done payload evolution to OpenAI Chat SSE. */
   chat_frames = 0;
   frames = "event: response.created\ndata: {\"type\":\"response.created\","
            "\"response\":{\"id\":\"resp_evo\",\"status\":\"in_progress\"}}\n\n"
            "event: response.output_item.added\ndata: {\"type\":\"response.output_item.added\","
            "\"output_index\":0,\"item\":{\"id\":\"rs_0\",\"type\":\"reasoning\","
            "\"summary\":[{\"type\":\"summary_text\",\"text\":\"\"}]}}\n\n"
            "event: response.output_item.done\ndata: {\"type\":\"response.output_item.done\","
            "\"output_index\":0,\"item\":{\"id\":\"rs_0\",\"type\":\"reasoning\","
            "\"encrypted_content\":\"cipher\",\"summary\":[]}}\n\n"
            "event: response.output_item.added\ndata: {\"type\":\"response.output_item.added\","
            "\"output_index\":1,\"item\":{\"id\":\"fc_1\",\"type\":\"function_call\","
            "\"call_id\":\"call_1\",\"name\":\"read\",\"arguments\":\"{}\"}}\n\n"
            "event: response.output_item.done\ndata: {\"type\":\"response.output_item.done\","
            "\"output_index\":1,\"item\":{\"id\":\"fc_1\",\"type\":\"function_call\","
            "\"call_id\":\"call_1\",\"name\":\"read\","
            "\"arguments\":\"{\\\"path\\\":\\\"x\\\"}\"}}\n\n"
            "event: response.completed\ndata: {\"type\":\"response.completed\","
            "\"response\":{\"id\":\"resp_evo\",\"status\":\"completed\","
            "\"output\":[{\"id\":\"rs_0\",\"type\":\"reasoning\","
            "\"encrypted_content\":\"cipher\",\"summary\":[]},{\"id\":\"fc_1\","
            "\"type\":\"function_call\",\"call_id\":\"call_1\",\"name\":\"read\","
            "\"arguments\":\"{\\\"path\\\":\\\"x\\\"}\"}],\"usage\":{\"input_tokens\":4,"
            "\"output_tokens\":2}}}\n\n";
   server_chat_stream_init(&cstream, chat_emit, &chat_frames, "chatcmpl-3", "test-model", 1);
   assert(server_chat_stream_post(&cstream, AIMEE_WIRE_RESPONSES, "url", "auth", "{}", 2, "",
                                  "chatgpt", "gpt-6.2-sol", 100, &cresp) == 200);
   assert(cstream.used && cstream.streamed && chat_frames >= 2);
   assert(server_chat_stream_emit_terminal(&cstream, &cresp) == 0);
   aimee_response_free(&cresp);

   /* Verify post-stream synthesized tool_use blocks (e.g. completion gate after
    * live gemini_headless text deltas) are emitted before finish_reason:tool_calls. */
   chat_capture_t cap = {0};
   server_chat_stream_init(&cstream, chat_capture_emit, &cap, "chatcmpl-4", "gemini:gemini-4-neon",
                           1);
   server_chat_stream_on_text("Done writing widget.c.", &cstream);
   aimee_response_t synth = {0};
   synth.stop_reason = AIMEE_STOP_TOOL_USE;
   synth.usage_in = 10;
   synth.usage_out = 5;
   synth.content = calloc(2, sizeof *synth.content);
   assert(synth.content);
   synth.n_content = 2;
   synth.content[0].type = AIMEE_BLK_TEXT;
   synth.content[0].text = strdup("Done writing widget.c.");
   synth.content[1].type = AIMEE_BLK_TOOL_USE;
   synth.content[1].tool_id = strdup("call_aimee_completion_todos_1");
   synth.content[1].tool_name = strdup("bash");
   synth.content[1].tool_input = cJSON_Parse("{\"command\":\"true\"}");
   assert(server_chat_stream_emit_terminal(&cstream, &synth) == 0);
   assert(cap.count == 4); /* role + text + synthesized tool_call + terminal finish_reason */
   assert(strstr(cap.buf, "call_aimee_completion_todos_1") != NULL);
   assert(strstr(cap.buf, "\"name\":\"bash\"") != NULL);
   assert(strstr(cap.buf, "\"finish_reason\":\"tool_calls\"") != NULL);
   aimee_response_free(&synth);

   /* Verify direct Responses streaming emits reasoning, mcp_call (in_progress ->
    * completed/failed), message text, and response.completed with usage. */
   resp_capture_t rcap = {0};
   server_responses_stream_t dstream = {.emit = resp_capture_emit,
                                        .context = &rcap,
                                        .message_id = "resp_direct_1",
                                        .model = "gemini:gemini-4-neon",
                                        .created = 1700000000};
   server_responses_direct_t *direct =
       server_responses_direct_new(&dstream, dstream.message_id, dstream.model, dstream.created);
   assert(direct != NULL);
   dstream.direct = direct;
   dstream.direct_streamed = 1;
   server_responses_direct_on_thinking("checking tests", direct);
   gemini_headless_tool_event_t tstart = {.step_index = 2,
                                          .is_done = 0,
                                          .call_id = "agy_step_2",
                                          .server_label = "host",
                                          .tool_name = "host_exec",
                                          .arguments_json = "{\"command\":\"make test\"}"};
   server_responses_direct_on_tool(&tstart, direct);
   gemini_headless_tool_event_t tdone = {.step_index = 2,
                                         .is_done = 1,
                                         .is_error = 0,
                                         .duration_seconds = 0.8,
                                         .call_id = "agy_step_2",
                                         .server_label = "host",
                                         .tool_name = "host_exec",
                                         .arguments_json = "{\"command\":\"make test\"}",
                                         .output = "all green"};
   server_responses_direct_on_tool(&tdone, direct);
   server_responses_direct_on_text("Tests passed.", direct);
   server_responses_direct_flush(direct);
   aimee_response_t dresp = {.role = "assistant",
                             .stop_reason = AIMEE_STOP_END_TURN,
                             .usage_in = 120,
                             .usage_out = 30,
                             .usage_cache_read = 50};
   assert(server_responses_direct_complete(&dstream, &dresp) == 0);
   assert(strstr(rcap.buf, "response.reasoning_summary_text.delta:") != NULL);
   assert(strstr(rcap.buf, "\"type\":\"mcp_call\"") != NULL);
   assert(strstr(rcap.buf, "response.mcp_call.in_progress:") != NULL);
   assert(strstr(rcap.buf, "response.mcp_call.completed:") != NULL);
   assert(strstr(rcap.buf, "\"server_label\":\"host\"") != NULL);
   assert(strstr(rcap.buf, "\"name\":\"host_exec\"") != NULL);
   assert(strstr(rcap.buf, "\"output\":\"all green\"") != NULL);
   assert(strstr(rcap.buf, "response.output_text.delta:") != NULL);
   assert(strstr(rcap.buf, "response.completed:") != NULL);
   assert(strstr(rcap.buf, "\"cached_tokens\":50") != NULL);
   server_responses_direct_free(direct);
   puts("Responses transport: fragmentation, early deltas, truncation and persistence refusal "
        "passed");
   return 0;
}
