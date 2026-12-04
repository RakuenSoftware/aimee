/* server_coord_owner.c: durable owner of a coord job. See the header. */
#include "server_coord_owner.h"
#include "cJSON.h"
#include "db1_client/runtime_state.h"
#include "request_context.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Server-only keys: no client route writes this store. */
static void owner_key(int job_id, char *out, size_t cap)
{
   snprintf(out, cap, "coord_job_owner:%d", job_id);
}

int server_coord_owner_save(int job_id)
{
   const request_context_t *ctx = request_context_get();
   if (job_id <= 0)
      return -1;
   if (!ctx || ctx->vault_transport == ATTEST_NONE || !ctx->vault_principal[0])
      return 0;
   /* Identity and its capability ceiling only. The caller's token, retry keys and
    * memory tickets belong to the launching request and are never stored. */
   cJSON *owner = cJSON_CreateObject();
   char *wire = NULL;
   if (owner && cJSON_AddStringToObject(owner, "principal", ctx->principal) &&
       cJSON_AddStringToObject(owner, "vault_principal", ctx->vault_principal) &&
       cJSON_AddStringToObject(owner, "caller_subject", ctx->caller_subject) &&
       cJSON_AddNumberToObject(owner, "vault_transport", ctx->vault_transport) &&
       cJSON_AddNumberToObject(owner, "transport", ctx->transport) &&
       cJSON_AddNumberToObject(owner, "peer_uid", (double)ctx->peer_uid) &&
       cJSON_AddNumberToObject(owner, "capabilities", ctx->capabilities))
      wire = cJSON_PrintUnformatted(owner);
   cJSON_Delete(owner);
   char key[64];
   owner_key(job_id, key, sizeof key);
   int rc = wire ? db1_runtime_state_set(key, wire) : -1;
   free(wire);
   return rc == 0 ? 0 : -1;
}

static int owner_text(const cJSON *owner, const char *name, char *out, size_t cap)
{
   const char *value = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(owner, name));
   if (!value || strlen(value) >= cap)
      return -1;
   snprintf(out, cap, "%s", value);
   return 0;
}

static int owner_number(const cJSON *owner, const char *name, double min, double max, double *out)
{
   const cJSON *value = cJSON_GetObjectItemCaseSensitive(owner, name);
   if (!cJSON_IsNumber(value) || !(value->valuedouble >= min && value->valuedouble <= max))
      return -1;
   *out = value->valuedouble;
   return 0;
}

int server_coord_owner_bind(int job_id)
{
   request_context_clear();
   char key[64], wire[4096];
   owner_key(job_id, key, sizeof key);
   int found = db1_runtime_state_lookup(key, wire, sizeof wire);
   if (found < 0)
      return -1;
   if (found > 0 || !wire[0])
      return 0;
   request_context_t ctx = {0};
   double vault_transport, transport, peer_uid, capabilities;
   cJSON *owner = cJSON_Parse(wire);
   int bad =
       owner_text(owner, "principal", ctx.principal, sizeof ctx.principal) ||
       owner_text(owner, "vault_principal", ctx.vault_principal, sizeof ctx.vault_principal) ||
       owner_text(owner, "caller_subject", ctx.caller_subject, sizeof ctx.caller_subject) ||
       owner_number(owner, "vault_transport", ATTEST_NONE + 1, ATTEST_MTLS_CLIENT,
                    &vault_transport) ||
       owner_number(owner, "transport", REQ_TRANSPORT_UNKNOWN, REQ_TRANSPORT_TCP, &transport) ||
       owner_number(owner, "peer_uid", -1, 4294967295.0, &peer_uid) ||
       owner_number(owner, "capabilities", 0, 4294967295.0, &capabilities) ||
       !ctx.vault_principal[0];
   cJSON_Delete(owner);
   if (bad)
      return -1;
   ctx.vault_transport = (attested_transport_t)vault_transport;
   ctx.transport = (req_transport_t)transport;
   ctx.peer_uid = (long)peer_uid;
   ctx.capabilities = (unsigned int)capabilities;
   request_context_set(&ctx);
   return 1;
}

void server_coord_owner_unbind(void)
{
   request_context_clear();
}
