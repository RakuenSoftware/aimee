/* cli_session_start.c: client lifecycle hooks. SessionStart provisions the
 * session's hidden checkout; model context still enters through shared ingress. */
#include "cli_client.h"
#include "cli_session_start.h"
#include "session_degraded_notice.h"
#include "client_config.h"
#include "cJSON.h"
#include "client_session_worktree.h" /* client_session_id_publish */
#include "aimee_home.h"              /* aimee_home */
#include "hook_session_token.h"
#include "agent_code_capabilities.h"
#include "aimee_session_guidance.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

struct ss_sbuf
{
   char *p;
   size_t cap, len;
};
static void ss_add(struct ss_sbuf *b, const char *s)
{
   if (!s || !s[0])
      return;
   size_t n = strlen(s);
   if (b->len + n + 1 > b->cap)
   {
      size_t nc = b->cap ? b->cap : 1024;
      while (nc < b->len + n + 1)
         nc *= 2;
      char *np = realloc(b->p, nc);
      if (!np)
         return;
      b->p = np;
      b->cap = nc;
   }
   memcpy(b->p + b->len, s, n);
   b->len += n;
   b->p[b->len] = '\0';
}

/* A remote or long-running daemon cannot infer the thin client's active
 * checkout from its own process cwd. Carry it with every ordered memory read. */
static void ss_add_memory_cwd(cJSON *body)
{
   char cwd[4096];
   if (body && getcwd(cwd, sizeof(cwd)))
      cJSON_AddStringToObject(body, "cwd", cwd);
}

/* Render one recall section ([{title,description}|{text}]) as markdown. */
static void ss_render_section(struct ss_sbuf *b, const char *title, cJSON *arr)
{
   if (!cJSON_IsArray(arr) || cJSON_GetArraySize(arr) == 0)
      return;
   ss_add(b, "## ");
   ss_add(b, title);
   ss_add(b, "\n");
   cJSON *it = NULL;
   cJSON_ArrayForEach(it, arr)
   {
      const char *t = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "title"));
      const char *d = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "description"));
      if (!t)
         t = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "text"));
      if (!t && !d)
         continue;
      ss_add(b, "- ");
      if (t)
         ss_add(b, t);
      if (d && d[0])
      {
         ss_add(b, ": ");
         ss_add(b, d);
      }
      ss_add(b, "\n");
   }
   ss_add(b, "\n");
}

static const char *ss_registered_transport_guidance(void)
{
   const char *transport = getenv("AIMEE_HOOK_TRANSPORT");
   if (transport && strcmp(transport, "mcp") == 0)
      return "explore-with: Aimee MCP is the configured primary repository-intelligence "
             "surface. Before ordinary repository tools, start with its index capability "
             "using command=investigate and a plain-language summary of the task. Use "
             "find_symbol, callers, blast-radius, span, hybrid, and search_memory for targeted "
             "follow-up. The CLI is only for capabilities explicitly registered as "
             "CLI-only.\n" AIMEE_GUIDANCE_FIX_SCOPE_LINE AIMEE_GUIDANCE_MEMORY_PERSISTENCE_LINE;
   const char *cli = getenv("AIMEE_CLI_PATH");
   if (cli && cli[0])
   {
      static char guidance[8192];
      snprintf(guidance, sizeof(guidance),
               "explore-with: Aimee's registered CLI executable is `%s`; do not assume "
               "`aimee` is on PATH. Before ordinary repository tools, start with `%s index "
               "investigate \"<question>\"`. For targeted follow-up use `%s index find "
               "<symbol>`, `%s index callers <symbol>`, `%s index blast-radius <file>`, `%s "
               "index span <file> <start> <end>`, and `%s memory search <terms>`. Chain "
               "independent commands with && in one shell call. Shell stays right for "
               "building, running tests, and editing.\n%s%s",
               cli, cli, cli, cli, cli, cli, cli, AIMEE_GUIDANCE_FIX_SCOPE_LINE,
               AIMEE_GUIDANCE_MEMORY_PERSISTENCE_LINE);
      return guidance;
   }
   return AIMEE_GUIDANCE_BLOCK;
}

/* A recall that could not be read is not the same as a recall that was empty,
 * and the difference has to survive into the model's context. Without it the
 * envelope still arrives carrying the static guidance, so an outage is
 * indistinguishable from a turn where nothing applied.
 *
 * The wording and the trigger already exist, tested, in session_degraded_notice
 * -- written for exactly this ("the message is the only thing that stops an
 * agent reading an empty search result as an authoritative not-found"). It had
 * no caller in the shipped binary: its intended home, handle_session_start,
 * deliberately emits no context, so the notice was built into the CLI and never
 * rendered. This is that call site.
 *
 * A failed recall is itself proof that retrieval did not answer, so the
 * dependency state is known without a second request to /v1/ready. */
static void ss_add_recall_unavailable(struct ss_sbuf *b)
{
   char notice[640];
   if (ss_degraded_notice(NULL, "fail", notice, sizeof(notice)))
      ss_add(b, notice);
}

/* Emit a PreCompact additionalContext envelope for whatever is in b. */
static void ss_emit_precompact(struct ss_sbuf *b)
{
   if (!b->p || !b->p[0])
      return;
   cJSON *out = cJSON_CreateObject();
   if (!out)
      return;
   cJSON *hook_out = cJSON_AddObjectToObject(out, "hookSpecificOutput");
   if (hook_out)
   {
      cJSON_AddStringToObject(hook_out, "hookEventName", "PreCompact");
      struct ss_sbuf ctx = {0};
      ss_add(&ctx, "# Proactive Recall (re-primed after compaction)\n\n");
      ss_add(&ctx, b->p);
      cJSON_AddStringToObject(hook_out, "additionalContext", ctx.p ? ctx.p : b->p);
      char *s = cJSON_PrintUnformatted(out);
      if (s)
      {
         fputs(s, stdout);
         fputc('\n', stdout);
         free(s);
      }
      free(ctx.p);
   }
   cJSON_Delete(out);
}

/* Thin-client UserPromptSubmit hook (P1 context pre-injection for Claude Code).
 * Fires once per user turn. Fetches recall seeded by the user's prompt
 * (read-only POST /v1/memory/recall, task_hint = the prompt) and emits the
 * turn-relevant slices — wrapped as an <aimee-context> envelope with an
 * explore-with pointer at aimee's own retrieval tools — as the hook's
 * additionalContext, so Claude Code reasons over already-loaded context instead
 * of re-exploring the repo and, when it needs more, explores THROUGH aimee.
 *
 * Deliberately the Claude-Code delivery path for pre-injection: the Anthropic
 * /v1/messages proxy is kept a pure stateless wire-format proxy (mutating it
 * would corrupt the context Claude Code builds), so the envelope rides in via
 * the hook rather than the wire.
 *
 * Renders every section the recall returns, including the session-level ones.
 * This used to render only the per-turn slices on the grounds that identity,
 * preferences and rules "already land at SessionStart" -- but
 * handle_session_start deliberately emits no context (it would duplicate the
 * shared model-ingress context that only thin clients receive). On this path
 * nothing else injects them, so always-on rules were fetched and then
 * discarded, and a session could run with rules the model never saw. The
 * server decides what a per-turn recall contains; the hook's job is to deliver
 * it, not to second-guess which sections are worth showing.
 *
 * Always soft-fails (exit 0) so a prompt is never blocked -- but a failed
 * recall says so. */
/* Export complete bounded SDK JSONL observations for the separately named
 * canonical external archive. This is not host execution or resume authority.
 * Oversized/malformed/partial sources are withheld rather than silently repaired.
 * Best-effort for the hook: a failure never blocks the user's turn. The limit
 * leaves JSON-envelope headroom under the server's 3 MiB transcript route cap. */
#define SS_TRANSCRIPT_MAX     (2 * 1024 * 1024)
#define SS_TRANSCRIPT_POST_MS 5000
static void ss_record_transcript(const char *endpoint, const char *bearer, const char *session_id,
                                 const char *transcript_path)
{
   if (!endpoint || !session_id || !session_id[0] || !transcript_path || !transcript_path[0])
      return;
   FILE *fp = fopen(transcript_path, "rb");
   if (!fp)
      return;
   if (fseek(fp, 0, SEEK_END) != 0)
   {
      fclose(fp);
      return;
   }
   long fsz = ftell(fp);
   if (fsz <= 0)
   {
      fclose(fp);
      return;
   }
   /* A tail is not a complete SDK source snapshot. Do not silently promote a
    * clipped or partially written transcript to an imported archive. */
   if ((size_t)fsz > SS_TRANSCRIPT_MAX || fseek(fp, 0, SEEK_SET) != 0)
   {
      fclose(fp);
      return;
   }
   size_t want = (size_t)fsz;
   char *buf = malloc(want + 1);
   if (!buf)
   {
      fclose(fp);
      return;
   }
   size_t n = fread(buf, 1, want, fp);
   int incomplete = ferror(fp) || n != want || fgetc(fp) != EOF;
   fclose(fp);
   if (incomplete || memchr(buf, '\0', n))
   {
      free(buf);
      return;
   }
   buf[n] = '\0';
   char *scan = buf;

   cJSON *messages = cJSON_CreateArray();
   for (char *p = scan; messages && p && *p;)
   {
      char *nl = strchr(p, '\n');
      if (nl)
         *nl = '\0';
      if (*p)
      {
         const char *end = NULL;
         cJSON *obj = cJSON_ParseWithOpts(p, &end, 1);
         if (!obj || !cJSON_IsObject(obj))
         {
            cJSON_Delete(obj);
            cJSON_Delete(messages);
            messages = NULL;
            break;
         }
         cJSON_AddItemToArray(messages, obj);
      }
      if (!nl)
         break;
      p = nl + 1;
   }
   free(buf);

   if (!messages || cJSON_GetArraySize(messages) == 0)
   {
      cJSON_Delete(messages);
      return;
   }

   cJSON *body = cJSON_CreateObject();
   cJSON_AddStringToObject(body, "session_id", session_id);
   cJSON_AddItemToObject(body, "messages", messages); /* takes ownership */
   char *body_s = cJSON_PrintUnformatted(body);
   cJSON_Delete(body);
   if (!body_s)
      return;
   int status = 0;
   cJSON *resp = cli_http_request(endpoint, "POST", "/v1/sessions/record_transcript", body_s,
                                  bearer, SS_TRANSCRIPT_POST_MS, &status);
   free(body_s);
   cJSON_Delete(resp);
}

int handle_user_prompt_submit(void)
{
   char *stdin_data = read_stdin();
   cJSON *hook_json = stdin_data ? cJSON_Parse(stdin_data) : NULL;
   const char *prompt =
       hook_json ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(hook_json, "prompt"))
                 : NULL;
   int yield_only =
       hook_json && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(hook_json, "yield_only"));

   char rec_sid[64] = "";
   if (hook_json)
      (void)client_hook_payload_session_id(hook_json, rec_sid, sizeof(rec_sid));

   char *endpoint = cli_v1_client_endpoint();
   if (yield_only)
   {
      if (endpoint && rec_sid[0])
      {
         char *bearer = cli_v1_client_bearer();
         cJSON *body = cJSON_CreateObject();
         cJSON_AddStringToObject(body, "session_id", rec_sid);
         cJSON_AddBoolToObject(body, "user_prompt_submit", 1);
         cJSON_AddBoolToObject(body, "yield_only", 1);
         char *body_s = cJSON_PrintUnformatted(body);
         cJSON_Delete(body);
         int st = 0;
         if (body_s)
         {
            cJSON *r =
                cli_http_request(endpoint, "POST", "/v1/memory/recall", body_s, bearer, 5000, &st);
            cJSON_Delete(r);
         }
         free(body_s);
         free(bearer);
      }
      free(endpoint);
      cJSON_Delete(hook_json);
      free(stdin_data);
      return 0;
   }
   if (!prompt || !prompt[0])
   {
      free(endpoint);
      cJSON_Delete(hook_json);
      free(stdin_data);
      return 0;
   }
   char *bearer = endpoint ? cli_v1_client_bearer() : NULL;

   /* Log this session's conversation to DB1 under its real host id. The hook
    * payload carries both the session id and transcript_path (the SDK observations the
    * host keeps on disk); archive a complete supported snapshot each turn.
    * This does not supply host execution or native replay authority. Runs before the recall
    * round-trip; best-effort. */
   {
      const char *tpath =
          cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(hook_json, "transcript_path"));
      if (endpoint && rec_sid[0] && tpath)
         ss_record_transcript(endpoint, bearer, rec_sid, tpath);
   }

   int status = 0;
   cJSON *resp = NULL;
   const int recall_attempted = endpoint != NULL;
   if (endpoint)
   {
      cJSON *body = cJSON_CreateObject();
      cJSON_AddStringToObject(body, "task_hint", prompt);
      cJSON_AddBoolToObject(body, "session_start", 0);
      cJSON_AddBoolToObject(body, "user_prompt_submit", 1);
      if (rec_sid[0])
         cJSON_AddStringToObject(body, "session_id", rec_sid);
      ss_add_memory_cwd(body);
      char *body_s = cJSON_PrintUnformatted(body);
      cJSON_Delete(body);
      if (body_s)
         resp = cli_http_request(endpoint, "POST", "/v1/memory/recall", body_s, bearer, 15000,
                                 &status);
      free(body_s);
   }
   free(endpoint);
   free(bearer);
   cJSON_Delete(hook_json);
   free(stdin_data);

   struct ss_sbuf b = {0};
   if (resp && status == 200)
   {
      cJSON *recall = cJSON_GetObjectItemCaseSensitive(resp, "recall");
      ss_render_section(&b, "Always-On Rules", cJSON_GetObjectItem(recall, "always_on_rules"));
      ss_render_section(&b, "Identity", cJSON_GetObjectItem(recall, "identity"));
      ss_render_section(&b, "Preferences", cJSON_GetObjectItem(recall, "preferences"));
      ss_render_section(&b, "Active Context", cJSON_GetObjectItem(recall, "active_context"));
      ss_render_section(&b, "Open Commitments", cJSON_GetObjectItem(recall, "open_commitments"));
      ss_render_section(&b, "Reminders", cJSON_GetObjectItem(recall, "reminders"));
      ss_render_section(&b, "Directives", cJSON_GetObjectItem(recall, "directives"));
   }
   else if (recall_attempted)
   {
      /* Say it out loud. Emitting only the static guidance makes an outage look
       * exactly like "no rule matched": the reader cannot tell a clean turn
       * from one where every stored rule, preference and commitment was
       * unreadable, and silently proceeds as if unconstrained. */
      ss_add_recall_unavailable(&b);
   }

   /* The registered CLI/MCP guidance is useful even when recall is empty or the
    * server is temporarily unavailable. Keeping it outside the recall-success
    * branch makes a direct hook path obey the same activation contract as thin
    * clients and the shared model gateway. */
   struct ss_sbuf ctx = {0};
   ss_add(&ctx, "<aimee-context>\n");
   ss_add(&ctx, b.p);
   ss_add(&ctx, ss_registered_transport_guidance());
   ss_add(&ctx, "</aimee-context>");

   cJSON *out = cJSON_CreateObject();
   cJSON *hook_out = out ? cJSON_AddObjectToObject(out, "hookSpecificOutput") : NULL;
   if (hook_out && ctx.p)
   {
      cJSON_AddStringToObject(hook_out, "hookEventName", "UserPromptSubmit");
      cJSON_AddStringToObject(hook_out, "additionalContext", ctx.p);
      char *s = cJSON_PrintUnformatted(out);
      if (s)
      {
         fputs(s, stdout);
         fputc('\n', stdout);
         free(s);
      }
   }
   free(ctx.p);
   cJSON_Delete(out);
   free(b.p);
   cJSON_Delete(resp);
   return 0;
}

/* Thin-client PreCompact hook (P3 re-prime). Claude Code fires PreCompact just
 * before it compacts the conversation, which drops the session-start context.
 * Re-emit the durable recall (same broad read-only POST /v1/memory/recall as
 * session-start) as additionalContext so the post-compaction context still
 * carries identity/preferences/rules/active-context. Soft-fails (exit 0). */
int handle_pre_compact(void)
{
   char *stdin_data = read_stdin();
   free(stdin_data); /* PreCompact payload is informational; recall is broad. */

   char *endpoint = cli_v1_client_endpoint();
   if (!endpoint)
      return 0;
   char *bearer = cli_v1_client_bearer();

   cJSON *body = cJSON_CreateObject();
   cJSON_AddStringToObject(body, "task_hint", "compaction re-prime");
   cJSON_AddBoolToObject(body, "session_start", 1);
   ss_add_memory_cwd(body);
   char *body_s = cJSON_PrintUnformatted(body);
   cJSON_Delete(body);

   int status = 0;
   cJSON *resp =
       cli_http_request(endpoint, "POST", "/v1/memory/recall", body_s, bearer, 30000, &status);
   free(endpoint);
   free(bearer);
   free(body_s);
   struct ss_sbuf b = {0};
   if (!resp || status != 200)
   {
      /* Compaction has just dropped the conversation. Returning silently here
       * leaves the fresh context with no recall and no hint that recall was
       * even attempted, which is the worst moment to be quietly unconstrained. */
      ss_add_recall_unavailable(&b);
      ss_emit_precompact(&b);
      free(b.p);
      cJSON_Delete(resp);
      return 0;
   }

   cJSON *recall = cJSON_GetObjectItemCaseSensitive(resp, "recall");
   ss_render_section(&b, "Always-On Rules", cJSON_GetObjectItem(recall, "always_on_rules"));
   ss_render_section(&b, "Identity", cJSON_GetObjectItem(recall, "identity"));
   ss_render_section(&b, "Preferences", cJSON_GetObjectItem(recall, "preferences"));
   ss_render_section(&b, "Active Context", cJSON_GetObjectItem(recall, "active_context"));
   ss_render_section(&b, "Open Commitments", cJSON_GetObjectItem(recall, "open_commitments"));
   ss_render_section(&b, "Reminders", cJSON_GetObjectItem(recall, "reminders"));
   ss_render_section(&b, "Directives", cJSON_GetObjectItem(recall, "directives"));

   ss_emit_precompact(&b);
   free(b.p);
   cJSON_Delete(resp);
   return 0;
}

int handle_session_start(int json_output)
{
   client_config_set_cache_enabled(1);
   char *stdin_data = read_stdin();

   /* Pin the aimee session_id to the host-provided value so DB1 session_state
    * rows line up with hooks.pre / hooks.post. Falls back to known session
    * env vars when the host omits it (e.g. test harnesses piping empty stdin). */
   char hook_sid[64] = "";
   const char *sid = NULL;
   cJSON *hook_json = stdin_data ? cJSON_Parse(stdin_data) : NULL;
   if (client_hook_payload_session_id(hook_json, hook_sid, sizeof(hook_sid)))
      sid = hook_sid;

   /* Share it with the rest of the session BEFORE any transport choice, because
    * both branches below return.
    *
    * This hook holds the only authoritative copy of the host's session id, and
    * used to keep it: it built its worktree from the id and then exited. `aimee
    * mcp serve`, which has no way to learn it, fell through to minting a random
    * one -- so the same Claude Code session ran on TWO session ids and therefore
    * two worktrees, with the proxy (and every delegate and `aimee git` call
    * behind it) bound to the empty one and refusing the worktree that actually
    * held the work. Publishing here is the half of that rendezvous that was
    * never written; the reader has always been there. */
   if (sid && sid[0])
      (void)client_session_id_publish(sid, aimee_home());

   /* A lifecycle hook cannot chdir its parent, but it can materialize the
    * checkout before the first tool call. The PreToolUse adapter then routes
    * inputs without emitting model context or asking the user to manage git. */
   char cwd[4096];
   const char *payload_cwd = NULL;
   cJSON *jcwd = hook_json ? cJSON_GetObjectItemCaseSensitive(hook_json, "cwd") : NULL;
   if (cJSON_IsString(jcwd) && jcwd->valuestring[0])
      payload_cwd = jcwd->valuestring;
   else if (getcwd(cwd, sizeof cwd))
      payload_cwd = cwd;
   if (client_config_workspace_contains(payload_cwd) == 0)
   {
      cJSON_Delete(hook_json);
      free(stdin_data);
      return 0;
   }
   char worktree[4096];
   int wt = client_session_worktree_ensure_at(sid, payload_cwd, worktree, sizeof worktree);
   if (wt == -2)
   {
      fprintf(stderr, "aimee: could not initialize this session's isolated workspace\n");
      cJSON_Delete(hook_json);
      free(stdin_data);
      return 2;
   }

   /* Establish the authenticated identity used by every later pre/post hook.
    * This remains fail-open for availability: worktree routing is local and a
    * temporarily unavailable policy plane must not prevent the host starting.
    * An old/stale token is removed whenever the authority cannot renew it. */
   const char *hook_client = getenv("AIMEE_HOOK_CLIENT");
   if (sid && sid[0] && hook_client && hook_client[0])
   {
      cJSON *req = cJSON_CreateObject();
      cJSON_AddStringToObject(req, "method", "hooks.session_start");
      cJSON_AddStringToObject(req, "session_id", sid);
      cJSON_AddStringToObject(req, "harness_client", hook_client);
      cJSON_AddStringToObject(req, "hook_input", stdin_data ? stdin_data : "");
      cJSON_AddBoolToObject(req, "nonblocking", 1);
      cJSON *resp = cli_v1_dispatch(req, 5000);
      cJSON_Delete(req);
      const char *token =
          resp ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(resp, "hook_token")) : NULL;
      if (!token || hook_session_token_store(aimee_home(), sid, hook_client, token) != 0)
         (void)hook_session_token_delete(aimee_home(), sid, hook_client);
      cJSON_Delete(resp);
   }

   /* Success is deliberately empty. Emitting additionalContext would expose an
    * implementation detail and duplicate shared model-ingress context. */
   if (json_output)
      puts("{\"exit_code\":0}");
   else if (hook_client &&
            (strcmp(hook_client, "antigravity") == 0 || strcmp(hook_client, "agy") == 0))
      puts("{}");
   cJSON_Delete(hook_json);
   free(stdin_data);
   return 0;
}

int handle_session_end(int json_output)
{
   char *stdin_data = read_stdin();
   cJSON *hook_json = stdin_data ? cJSON_Parse(stdin_data) : NULL;
   char hook_sid[64] = "";
   const char *sid =
       client_hook_payload_session_id(hook_json, hook_sid, sizeof(hook_sid)) ? hook_sid : NULL;
   const char *hook_client = getenv("AIMEE_HOOK_CLIENT");
   if (sid && sid[0] && hook_client && hook_client[0])
   {
      char token[HOOK_SESSION_TOKEN_CAP];
      if (hook_session_token_load(aimee_home(), sid, hook_client, token) == 0)
      {
         cJSON *req = cJSON_CreateObject();
         cJSON_AddStringToObject(req, "method", "hooks.session_end");
         cJSON_AddStringToObject(req, "session_id", sid);
         cJSON_AddStringToObject(req, "harness_client", hook_client);
         cJSON_AddStringToObject(req, "hook_token", token);
         memset(token, 0, sizeof(token));
         cJSON *resp = cli_v1_dispatch(req, 3000);
         cJSON_Delete(resp);
         cJSON_Delete(req);
      }
      (void)hook_session_token_delete(aimee_home(), sid, hook_client);
   }
   char cwd[4096];
   const char *payload_cwd = NULL;
   cJSON *jcwd = hook_json ? cJSON_GetObjectItemCaseSensitive(hook_json, "cwd") : NULL;
   if (cJSON_IsString(jcwd) && jcwd->valuestring[0])
      payload_cwd = jcwd->valuestring;
   else if (getcwd(cwd, sizeof cwd))
      payload_cwd = cwd;
   (void)client_session_worktree_release_at(sid, payload_cwd);
   if (json_output)
      puts("{\"exit_code\":0}");
   else if (hook_client &&
            (strcmp(hook_client, "antigravity") == 0 || strcmp(hook_client, "agy") == 0))
      puts("{}");
   cJSON_Delete(hook_json);
   free(stdin_data);
   return 0;
}
