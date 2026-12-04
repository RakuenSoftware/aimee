/* A coord job's tasks run as the caller that launched it, after that request ended. */
#include "../server/server_coord_dispatcher.c"
#include "request_context.h"
#include <assert.h>

static char stored_key[64], stored[4096];
static int set_rc, lookup_rc, writes;

int db1_runtime_state_set(const char *key, const char *value)
{
   writes++;
   if (set_rc)
      return set_rc;
   snprintf(stored_key, sizeof stored_key, "%s", key);
   snprintf(stored, sizeof stored, "%s", value);
   return 0;
}
int db1_runtime_state_lookup(const char *key, char *out, size_t cap)
{
   out[0] = 0;
   if (lookup_rc)
      return lookup_rc;
   if (strcmp(key, stored_key))
      return 1;
   snprintf(out, cap, "%s", stored);
   return 0;
}

/* The real sweep over two one-task jobs; only the store and the spawn are faked. */
static int claimed[2], spawned;
static compute_ctx_t seen[2];
int config_present(void)
{
   return 0;
}
int config_module_delegates(void)
{
   return 1;
}
int config_module_enabled(int config, int fallback)
{
   (void)config;
   return fallback;
}
int gw_orch_delegates_enabled(void)
{
   return 1;
}
int gw_orch_delegates_run(const gw_turn_capabilities_t *caps, const char *turn, const char *role,
                          const aimee_message_t *message, int enabled)
{
   (void)turn;
   (void)enabled;
   return caps->spawn_delegate(caps->ctx, role, message);
}
int db1_coord_job_list_active_ids(int *ids, int max)
{
   assert(max >= 2);
   ids[0] = 7;
   ids[1] = 8;
   return 2;
}
int db1_coord_job_get(int id, db1_coord_job_t *job)
{
   memset(job, 0, sizeof *job);
   job->id = id;
   job->max_concurrent = 2;
   return 0;
}
int db1_coord_job_claim_next(int id, const char *owner, db1_coord_task_t *task)
{
   (void)owner;
   (void)task;
   return claimed[id - 7]++ ? -1 : id;
}
int db1_coord_task_get_dispatch(int id, char *role, size_t role_n, aimee_message_t *message,
                                char *files, size_t files_n, char *cwd, size_t cwd_n, char *persona,
                                size_t persona_n)
{
   (void)id;
   (void)files;
   (void)files_n;
   (void)cwd;
   (void)cwd_n;
   (void)persona;
   (void)persona_n;
   snprintf(role, role_n, "explain");
   message->role = strdup("user");
   message->blocks = calloc(1, sizeof *message->blocks);
   message->n_blocks = 1;
   message->blocks[0].type = AIMEE_BLK_TEXT;
   message->blocks[0].text = strdup("read a file");
   return 0;
}
int db1_coord_job_fail_task_owned(int id, const char *owner, const char *error)
{
   (void)id;
   (void)owner;
   (void)error;
   assert(0);
   return -1;
}
int db1_coord_job_release_task(int id)
{
   (void)id;
   assert(0);
   return -1;
}
int db1_coord_job_recover_owner(const char *owner, int max, int *requeued, int *failed)
{
   (void)owner;
   (void)max;
   (void)requeued;
   (void)failed;
   return 0;
}
int delegate_role_is_write(const char *role)
{
   (void)role;
   return 0;
}
int delegate_spawn_ondemand(compute_ctx_t *ctx)
{
   seen[spawned++] = *ctx;
   cJSON_Delete(ctx->req);
   free(ctx);
   return 0;
}
void compute_ctx_free(compute_ctx_t *ctx)
{
   (void)ctx;
   assert(0);
}
int platform_random_bytes(void *out, size_t size)
{
   memset(out, 0x35, size);
   return 0;
}
server_control_scope_t *server_control_scope_current(void)
{
   return NULL;
}
int server_control_scope_can_reply(const server_control_scope_t *scope)
{
   (void)scope;
   return 0;
}
const char *agent_get_request_vault_principal(void)
{
   return "";
}

int main(void)
{
   /* Context-free server work has no owner to record. */
   request_context_clear();
   assert(server_coord_owner_save(7) == 0 && writes == 0);
   assert(server_coord_owner_bind(7) == 0 && !request_context_get());

   request_context_t ctx = {0};
   snprintf(ctx.principal, sizeof ctx.principal, "uid:1000");
   snprintf(ctx.vault_principal, sizeof ctx.vault_principal, "uid:1000");
   snprintf(ctx.caller_subject, sizeof ctx.caller_subject, "someone");
   snprintf(ctx.caller_authorization, sizeof ctx.caller_authorization, "secret-token");
   snprintf(ctx.request_id, sizeof ctx.request_id, "launch-request");
   ctx.vault_transport = ATTEST_UDS_PEERCRED;
   ctx.transport = REQ_TRANSPORT_UDS;
   ctx.peer_uid = 1000;
   ctx.capabilities = 0xffffffffu;
   request_context_set(&ctx);
   assert(server_coord_owner_save(7) == 0 && writes == 1);
   assert(!strstr(stored, "secret-token") && !strstr(stored, "launch-request"));

   assert(server_coord_owner_bind(7) == 1);
   const request_context_t *bound = request_context_get();
   assert(bound && !strcmp(bound->principal, "uid:1000"));
   assert(!strcmp(bound->vault_principal, "uid:1000") && !strcmp(bound->caller_subject, "someone"));
   assert(bound->vault_transport == ATTEST_UDS_PEERCRED && bound->transport == REQ_TRANSPORT_UDS);
   assert(bound->peer_uid == 1000 && bound->capabilities == 0xffffffffu);
   assert(!bound->caller_authorization[0] && !bound->request_id[0]);

   /* Job 7 runs as its launcher, job 8 (launched by nobody) does not. */
   request_context_clear();
   static char server;
   g_ctx = (server_ctx_t *)&server; /* only passed through */
   int active = 0;
   assert(dispatcher_sweep(&active) == 2 && active && spawned == 2);
   assert(seen[0].request_context.active && seen[0].attested_transport == ATTEST_UDS_PEERCRED);
   assert(!strcmp(seen[0].vault_principal, "uid:1000") && seen[0].conn_caps == 0xffffffffu);
   assert(!strcmp(seen[0].request_context.value.principal, "uid:1000"));
   assert(strlen(seen[0].request_context.value.request_id) == 32);
   assert(!seen[1].request_context.active && !seen[1].vault_principal[0] && !seen[1].conn_caps);
   assert(!request_context_get());

   /* An unreadable owner leaves the tasks pending. */
   claimed[0] = claimed[1] = 0;
   lookup_rc = -1;
   assert(dispatcher_sweep(&active) == 0 && !claimed[0] && !claimed[1]);
   lookup_rc = 0;

   /* Another job never inherits the previous job's owner. */
   assert(server_coord_owner_bind(8) == 0 && !request_context_get());
   request_context_set(&ctx);
   lookup_rc = -1;
   assert(server_coord_owner_bind(7) == -1 && !request_context_get());
   lookup_rc = 0;
   const char *bad[] = {"not json", "{}",
                        "{\"principal\":\"p\",\"vault_principal\":\"\",\"caller_subject\":\"\","
                        "\"vault_transport\":1,\"transport\":1,\"peer_uid\":1,\"capabilities\":1}",
                        "{\"principal\":\"p\",\"vault_principal\":\"p\",\"caller_subject\":\"\","
                        "\"vault_transport\":0,\"transport\":1,\"peer_uid\":1,\"capabilities\":1}"};
   for (size_t i = 0; i < sizeof bad / sizeof *bad; i++)
   {
      snprintf(stored, sizeof stored, "%s", bad[i]);
      assert(server_coord_owner_bind(7) == -1 && !request_context_get());
   }

   request_context_set(&ctx);
   set_rc = -1;
   assert(server_coord_owner_save(7) == -1);
   server_coord_owner_unbind();
   assert(!request_context_get());
   puts("coord owner: all tests passed");
   return 0;
}
