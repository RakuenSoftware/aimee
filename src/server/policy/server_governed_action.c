/* Host transport for tool-owner resources, memory-owner freshness and durable
 * execution-policy decisions. This file makes no memory eligibility decision. */
#include "agent_exec.h"
#include "server.h"
#include "db1_client/session_state.h"
#include "ingress_preinject.h"
#include "module_commands.h"
#include "request_context.h"
#include "server_session_capture.h"
#include "util.h"
#include <pthread.h>
#include <aimee/tools/module_api.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct
{
   char attempt[128], session[129], principal[129], actor[VAULT_PRINCIPAL_MAX];
   char turn_session[128], turn[128], refusal[128];
   cJSON *intent, *verification_request, *existing_receipt;
} action_state_t;
static _Thread_local action_state_t action_state;
struct policy_action_scope
{
   action_state_t saved;
   struct policy_action_scope *previous;
};
static _Thread_local policy_action_scope_t *action_scope;

int policy_action_scope_push(policy_action_scope_t **out)
{
   if (!out || *out)
      return -1;
   policy_action_scope_t *scope = calloc(1, sizeof *scope);
   if (!scope)
      return -1;
   scope->saved = action_state;
   scope->previous = action_scope;
   memset(&action_state, 0, sizeof action_state);
   action_scope = scope;
   *out = scope;
   return 0;
}
int policy_action_scope_pop(policy_action_scope_t *scope)
{
   if (!scope || action_scope != scope)
      return -1;
   cJSON_Delete(action_state.intent);
   cJSON_Delete(action_state.verification_request);
   cJSON_Delete(action_state.existing_receipt);
   action_state = scope->saved;
   action_scope = scope->previous;
   free(scope);
   return 0;
}

void policy_action_attempt(const char *attempt)
{
   snprintf(action_state.attempt, sizeof(action_state.attempt), "%s", attempt ? attempt : "");
   action_state.refusal[0] = 0;
   action_state.turn_session[0] = action_state.turn[0] = 0;
   cJSON_Delete(action_state.existing_receipt);
   action_state.existing_receipt = NULL;
   cJSON_Delete(action_state.intent);
   action_state.intent = NULL;
   cJSON_Delete(action_state.verification_request);
   action_state.verification_request = NULL;
}

static const char *action_text(const cJSON *object, const char *key)
{
   const char *value = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(object, key));
   return value ? value : "";
}

static cJSON *action_store(const char *principal, const char *sid, cJSON *request)
{
   char *wire = cJSON_PrintUnformatted(request);
   char *reply = malloc(65536);
   cJSON *result = NULL;
   if (wire && reply && db1_governed_action_apply(principal, sid, wire, reply, 65536) == 0)
      result = cJSON_Parse(reply);
   free(wire);
   free(reply);
   return result;
}

/* A copied host binding carries the parent across native task/session forks.
 * Bind before exploration replaces that binding with the child's fresh one. */
int policy_action_inherit(const char *session)
{
   const request_context_t *ctx = request_context_get();
   if (!ctx || !ctx->exploration_binding[0] || !session || !session[0])
      return 0;
   cJSON *binding = cJSON_Parse(ctx->exploration_binding);
   const char *parent = action_text(binding, "session");
   if (!parent[0] || !strcmp(parent, session))
   {
      cJSON_Delete(binding);
      return 0;
   }
   int accepted = 0;
   if (!strcmp(action_text(binding, "principal"), request_context_session_actor(ctx)))
   {
      cJSON *request = cJSON_CreateObject();
      cJSON_AddStringToObject(request, "operation", "fork");
      cJSON_AddStringToObject(request, "parent_session", parent);
      cJSON *reply = action_store(request_context_session_actor(ctx), session, request);
      accepted = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(reply, "allowed"));
      cJSON_Delete(reply);
      cJSON_Delete(request);
   }
   cJSON_Delete(binding);
   if (!accepted)
      (void)request_context_refuse_assembly("action_lineage_unavailable");
   return accepted ? 0 : -1;
}

struct action_evidence_scope
{
   void **guard;
   cJSON *request;
   cJSON *result;
};

static void action_evidence_cancel(void *opaque)
{
   struct action_evidence_scope *scope = opaque;
   int previous_cancel_state;
   (void)pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &previous_cancel_state);
   cJSON_Delete(scope->request);
   cJSON_Delete(scope->result);
   void *guard = *scope->guard;
   *scope->guard = NULL;
   ingress_preinject_release_send_guard(guard);
   (void)pthread_setcancelstate(previous_cancel_state, NULL);
}

static cJSON *action_evidence_retained(const request_context_t *ctx, void **guard)
{
   extern int aimee_module_ingress_action_retry_requested(const cJSON *) __attribute__((weak));
   struct action_evidence_scope scope = {.guard = guard};
   cJSON *volatile accepted = NULL;
   /* The trusted adapter decides whether a closed owner reply permits retry.
    * No intent or effect exists yet; the same host arguments are sent again. */
   pthread_cleanup_push(action_evidence_cancel, &scope);
   scope.request = cJSON_CreateObject();
   cJSON_AddStringToObject(scope.request, "operation", "action-evidence");
   cJSON_AddStringToObject(scope.request, "source_release_ticket", ctx->memory_source_release);
   cJSON_AddStringToObject(scope.request, "request_id", ctx->request_id);
   cJSON_AddStringToObject(scope.request, "principal", ctx->principal);
   cJSON_AddStringToObject(scope.request, "caller_subject", ctx->caller_subject);
   for (int attempt = 0; attempt < 2; ++attempt)
   {
      if (ingress_preinject_acquire_send_guard(guard) != 0)
         break;
      int rc = aimee_module_commands_dispatch_internal_caller_timeout(
          "memory.runtime", scope.request, 2500, &scope.result);
      if (rc == 1 && !strcmp(action_text(scope.result, "status"), "ok"))
      {
         accepted = scope.result;
         scope.result = NULL;
         break;
      }
      int retry = rc == 1 && !attempt && aimee_module_ingress_action_retry_requested &&
                  aimee_module_ingress_action_retry_requested(scope.result) == 1;
      cJSON_Delete(scope.result);
      scope.result = NULL;
      if (!retry || !ingress_preinject_complete_send_guard(guard))
         break;
   }
   cJSON_Delete(scope.request);
   scope.request = NULL;
   pthread_cleanup_pop(0);
   return accepted;
}

static cJSON *action_evidence(const request_context_t *ctx, void **guard)
{
   if (ctx->memory_source_release[0])
      return action_evidence_retained(ctx, guard);
   if (ctx->memory_receipt_required || ctx->context_refused)
      return NULL;
   /* Explicit absence of a retained memory handle is not a verified receipt. */
   cJSON *result = cJSON_CreateObject();
   cJSON_AddStringToObject(result, "evidence_sha256", "");
   cJSON_AddStringToObject(result, "context_receipt", "");
   cJSON_AddStringToObject(result, "revocation_generation", "no_retained_memory");
   cJSON_AddBoolToObject(result, "memory_required", 0);
   time_t now = time(NULL);
   struct tm utc;
   char stamp[32];
   gmtime_r(&now, &utc);
   strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%SZ", &utc);
   cJSON_AddStringToObject(result, "checked_at", stamp);
   now += 2;
   gmtime_r(&now, &utc);
   strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%SZ", &utc);
   cJSON_AddStringToObject(result, "expires_at", stamp);
   return result;
}

int policy_action_begin(const char *name, cJSON **arguments, const char *cwd, const char *sid,
                        int authorized)
{
   const request_context_t *ctx = request_context_get();
   snprintf(action_state.refusal, sizeof(action_state.refusal), "host_action_binding_unavailable");
   if (!ctx || ctx->context_refused || !ctx->principal[0] ||
       !request_context_session_actor(ctx)[0] || !ctx->request_id[0] || !sid || !sid[0] ||
       !action_state.attempt[0] || (!authorized && !(ctx->capabilities & CAP_TOOL_EXECUTE)) ||
       action_state.intent)
   {
      policy_unknown_effect_clear();
      return -1;
   }
   if (policy_action_inherit(sid) != 0)
   {
      snprintf(action_state.refusal, sizeof(action_state.refusal), "action_lineage_unavailable");
      policy_unknown_effect_clear();
      return -1;
   }
   /* The journal may belong to a verified source session while a private child
    * owns the canonical destination. Only the retained host capture supplies
    * this tuple; public tool arguments cannot nominate a turn. */
   server_session_capture_t *capture = NULL;
   if (server_session_capture_retain_current(sid, request_context_session_actor(ctx), &capture) ||
       (ctx->model_execution && !ctx->operator_script_origin && !capture))
   {
      policy_unknown_effect_clear();
      return -1;
   }
   const char *turn_session = server_session_capture_session(capture);
   const char *turn = server_session_capture_turn(capture);
   if (capture && (!server_session_capture_accepting(capture) || !turn_session ||
                   !turn_session[0] || strlen(turn_session) >= sizeof action_state.turn_session ||
                   !turn || !turn[0] || strlen(turn) >= sizeof action_state.turn))
   {
      server_session_capture_release(capture);
      policy_unknown_effect_clear();
      return -1;
   }
   int rc = -1;
   void *guard = NULL;
   cJSON *caller = cJSON_CreateObject(), *request = cJSON_CreateObject();
   cJSON_AddBoolToObject(caller, "authenticated", 1);
   cJSON_AddStringToObject(caller, "principal", ctx->principal);
   cJSON_AddStringToObject(request, "tool", name);
   cJSON_AddStringToObject(request, "directory", cwd ? cwd : "");
   cJSON_AddItemToObject(request, "arguments", cJSON_Duplicate(*arguments, 1));
   snprintf(action_state.refusal, sizeof(action_state.refusal),
            "exact_resource_adapter_unavailable");
   cJSON *resource = aimee_module_command_call_context(AIMEE_TOOLS_EVENT_ACTION_RESOURCE,
                                                       AIMEE_TOOLS_STAGE_ACTION_RESOURCE,
                                                       "describe", request, caller);
   cJSON_Delete(caller);
   cJSON_Delete(request);
   request = NULL;
   cJSON *effective = cJSON_GetObjectItemCaseSensitive(resource, "effective_arguments");
   cJSON *evidence = NULL, *intent = NULL, *decision = NULL, *next = NULL;
   if (!cJSON_IsObject(effective) || !action_text(resource, "class")[0] ||
       (!strcmp(action_text(resource, "class"), "external_publish") &&
        !ctx->memory_source_release[0]))
      goto done;
   /* Execute exactly the owner-canonical arguments, after all host rewrites. */
   cJSON_Delete(*arguments);
   *arguments = cJSON_Duplicate(effective, 1);
   char *wire = cJSON_PrintUnformatted(*arguments);
   char reason[256];
   snprintf(action_state.refusal, sizeof(action_state.refusal), "current_operator_policy_refused");
   if (!wire || policy_recheck_action_tool_attempt(
                    name, "filesystem", wire, action_state.attempt,
                    (!strcmp(action_text(resource, "class"), "read_only") ||
                     !strcmp(action_text(resource, "class"), "sensitive_read"))
                        ? AIMEE_TOOL_POLICY_READ
                        : 0,
                    reason, sizeof(reason)) != 0)
   {
      free(wire);
      goto done;
   }
   free(wire);
   snprintf(action_state.refusal, sizeof(action_state.refusal),
            "current_memory_evidence_unavailable");
   evidence = action_evidence(ctx, &guard);
   if (!evidence)
      goto done;
   intent = cJSON_CreateObject();
   cJSON_AddStringToObject(intent, "request_id", ctx->request_id);
   cJSON *task_binding = cJSON_Parse(ctx->exploration_binding);
   const char *task =
       !strcmp(action_text(task_binding, "principal"), request_context_session_actor(ctx))
           ? action_text(task_binding, "task")
           : "";
   cJSON_AddStringToObject(intent, "task_id", task[0] ? task : sid);
   cJSON_Delete(task_binding);
   cJSON_AddStringToObject(intent, "attempt_id", action_state.attempt);
   cJSON_AddStringToObject(intent, "tool", name);
   cJSON_AddStringToObject(intent, "action_class", action_text(resource, "class"));
   cJSON_AddStringToObject(intent, "destination", action_text(resource, "destination"));
   cJSON_AddStringToObject(intent, "payload_sha256", action_text(resource, "payload_sha256"));
   cJSON_AddStringToObject(intent, "work_units", action_text(resource, "request_bytes"));
   cJSON_AddStringToObject(intent, "purpose", "authorized tool invocation");
   const char *fields[] = {"evidence_sha256", "context_receipt", "revocation_generation"};
   for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); i++)
      cJSON_AddStringToObject(intent, fields[i], action_text(evidence, fields[i]));
   request = cJSON_CreateObject();
   cJSON_AddStringToObject(request, "operation", "issue");
   if (capture)
   {
      cJSON_AddStringToObject(request, "turn_session_id", turn_session);
      cJSON_AddStringToObject(request, "turn_id", turn);
   }
   cJSON_AddItemToObject(request, "arguments", cJSON_Duplicate(*arguments, 1));
   cJSON_AddStringToObject(request, "registry_class", action_text(resource, "class"));
   cJSON_AddItemToObject(request, "intent", intent);
   intent = NULL;
   snprintf(action_state.refusal, sizeof(action_state.refusal), "action_owner_unavailable");
   decision = action_store(request_context_session_actor(ctx), sid, request);
   next = cJSON_Duplicate(cJSON_GetObjectItemCaseSensitive(
                              cJSON_GetObjectItemCaseSensitive(decision, "receipt"), "intent"),
                          1);
   if (!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(decision, "allowed")) || !next)
   {
      if (action_text(decision, "reason")[0])
         snprintf(action_state.refusal, sizeof(action_state.refusal), "%s",
                  action_text(decision, "reason"));
      goto done;
   }
   cJSON_ReplaceItemInObjectCaseSensitive(request, "intent", cJSON_Duplicate(next, 1));
   cJSON_AddBoolToObject(evidence, "authorized", 1);
   cJSON_AddStringToObject(evidence, "policy_generation", action_text(next, "policy_generation"));
   cJSON_AddItemToObject(request, "freshness", evidence);
   evidence = NULL;
   const char *operations[] = {"admit", "dispatch"};
   int refreshed = 0;
   for (size_t i = 0; i < 2; i++)
   {
      cJSON_ReplaceItemInObjectCaseSensitive(request, "operation",
                                             cJSON_CreateString(operations[i]));
      cJSON_Delete(decision);
      decision = action_store(request_context_session_actor(ctx), sid, request);
      /* A freshness proof spans a sub-second admission lease. When the bus
       * round trips outlast it, the policy asks for fresh evidence, never a
       * replay: renew it once and retry this step. The intent's evidence,
       * context and revocation commitments must be unchanged. */
      if (!refreshed &&
          !strcmp(action_text(decision, "reason"), "freshness_or_authority_unavailable"))
      {
         refreshed = 1;
         ingress_preinject_release_send_guard(guard);
         guard = NULL;
         snprintf(action_state.refusal, sizeof(action_state.refusal),
                  "current_memory_evidence_unavailable");
         evidence = action_evidence(ctx, &guard);
         if (!evidence)
            goto done;
         for (size_t f = 0; f < sizeof(fields) / sizeof(fields[0]); f++)
            if (strcmp(action_text(evidence, fields[f]), action_text(next, fields[f])))
               goto done;
         cJSON_AddBoolToObject(evidence, "authorized", 1);
         cJSON_AddStringToObject(evidence, "policy_generation",
                                 action_text(next, "policy_generation"));
         cJSON_ReplaceItemInObjectCaseSensitive(request, "freshness", evidence);
         evidence = NULL;
         i--;
         continue;
      }
      if (!cJSON_IsTrue(
              cJSON_GetObjectItemCaseSensitive(decision, i ? "dispatch_allowed" : "allowed")))
      {
         if (action_text(decision, "reason")[0])
            snprintf(action_state.refusal, sizeof(action_state.refusal), "%s",
                     action_text(decision, "reason"));
         if (cJSON_IsObject(cJSON_GetObjectItemCaseSensitive(decision, "receipt")))
            action_state.existing_receipt = cJSON_Duplicate(decision, 1);
         goto done;
      }
   }
   action_state.intent = next;
   next = NULL;
   action_state.verification_request = cJSON_CreateObject();
   cJSON_AddStringToObject(action_state.verification_request, "tool", name);
   cJSON_AddStringToObject(action_state.verification_request, "directory", cwd);
   cJSON_AddItemToObject(action_state.verification_request, "arguments",
                         cJSON_Duplicate(*arguments, 1));
   cJSON_AddStringToObject(action_state.verification_request, "destination",
                           action_text(action_state.intent, "destination"));
   cJSON_AddStringToObject(action_state.verification_request, "payload_sha256",
                           action_text(action_state.intent, "payload_sha256"));
   snprintf(action_state.session, sizeof(action_state.session), "%s", sid);
   snprintf(action_state.principal, sizeof(action_state.principal), "%s", ctx->principal);
   snprintf(action_state.actor, sizeof(action_state.actor), "%s",
            request_context_session_actor(ctx));
   snprintf(action_state.turn_session, sizeof action_state.turn_session, "%s",
            turn_session ? turn_session : "");
   snprintf(action_state.turn, sizeof action_state.turn, "%s", turn ? turn : "");
   rc = 0;
   action_state.refusal[0] = 0;
done:
   if (rc)
      policy_unknown_effect_clear();
   ingress_preinject_release_send_guard(guard);
   cJSON_Delete(request);
   cJSON_Delete(resource);
   cJSON_Delete(evidence);
   cJSON_Delete(intent);
   cJSON_Delete(decision);
   cJSON_Delete(next);
   server_session_capture_release(capture);
   return rc;
}

char *policy_action_finish(const char *verdict, char *result, int *is_error)
{
   if (action_state.existing_receipt)
   {
      action_state.refusal[0] = 0;
      const char *state = action_text(
          cJSON_GetObjectItemCaseSensitive(action_state.existing_receipt, "receipt"), "state");
      if (is_error)
         *is_error = strcmp(state, "acknowledged") && strcmp(state, "effect_confirmed");
      char *prior = cJSON_PrintUnformatted(action_state.existing_receipt);
      cJSON_Delete(action_state.existing_receipt);
      action_state.existing_receipt = NULL;
      free(result);
      if (!prior && is_error)
         *is_error = 1;
      return prior ? prior : safe_strdup("error: prior action receipt unavailable; do not replay");
   }
   if (!action_state.intent)
   {
      if (!action_state.refusal[0])
         return result;
      if (is_error)
         *is_error = 1;
      cJSON *refusal = cJSON_CreateObject();
      cJSON_AddStringToObject(refusal, "status", "refused");
      cJSON_AddStringToObject(refusal, "reason", action_state.refusal);
      cJSON_AddBoolToObject(refusal, "dispatch_allowed", 0);
      char *encoded = cJSON_PrintUnformatted(refusal);
      cJSON_Delete(refusal);
      action_state.refusal[0] = 0;
      free(result);
      return encoded ? encoded : safe_strdup("error: governed action refused");
   }
   cJSON *request = cJSON_CreateObject(), *outcome = cJSON_CreateObject();
   cJSON_AddStringToObject(request, "operation", "outcome");
   cJSON_AddStringToObject(request, "registry_class",
                           action_text(action_state.intent, "action_class"));
   cJSON_AddItemToObject(request, "intent", cJSON_Duplicate(action_state.intent, 1));
   const char *state =
       result && verdict && strcmp(verdict, "ok") == 0 ? "acknowledged" : "outcome_unknown";
   cJSON *verification = NULL;
   if (strcmp(state, "acknowledged") == 0 &&
       strcmp(action_text(action_state.intent, "tool"), "write_file") == 0)
   {
      cJSON *caller = cJSON_CreateObject();
      cJSON_AddBoolToObject(caller, "authenticated", 1);
      cJSON_AddStringToObject(caller, "principal", action_state.principal);
      verification = aimee_module_command_call_context(AIMEE_TOOLS_EVENT_ACTION_RESOURCE,
                                                       AIMEE_TOOLS_STAGE_ACTION_RESOURCE, "verify",
                                                       action_state.verification_request, caller);
      cJSON_Delete(caller);
      if (strcmp(action_text(verification, "state"), "effect_confirmed") == 0 &&
          strcmp(action_text(verification, "destination"),
                 action_text(action_state.intent, "destination")) == 0 &&
          strcmp(action_text(verification, "payload_sha256"),
                 action_text(action_state.intent, "payload_sha256")) == 0 &&
          action_text(verification, "object_version")[0])
      {
         state = "effect_confirmed";
         cJSON_AddStringToObject(outcome, "object_version",
                                 action_text(verification, "object_version"));
      }
      else
         state = "outcome_unknown";
   }
   cJSON_Delete(verification);
   cJSON_Delete(action_state.verification_request);
   action_state.verification_request = NULL;
   cJSON_AddStringToObject(outcome, "state", state);
   cJSON_AddStringToObject(outcome, "evidence_ref", action_text(action_state.intent, "action_id"));
   cJSON_AddStringToObject(outcome, "destination", action_text(action_state.intent, "destination"));
   cJSON_AddStringToObject(outcome, "payload_sha256",
                           action_text(action_state.intent, "payload_sha256"));
   cJSON_AddItemToObject(request, "outcome", outcome);
   if (action_state.turn[0])
   {
      cJSON_AddStringToObject(request, "turn_session_id", action_state.turn_session);
      cJSON_AddStringToObject(request, "turn_id", action_state.turn);
   }
   cJSON *decision = action_store(action_state.actor, action_state.session, request);
   if (!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(decision, "allowed")))
      state = "outcome_unknown";
   cJSON *envelope = cJSON_CreateObject();
   cJSON_AddStringToObject(envelope, "action_id", action_text(action_state.intent, "action_id"));
   cJSON_AddStringToObject(envelope, "status", state);
   cJSON_AddStringToObject(envelope, "completion_claim",
                           strcmp(state, "acknowledged") == 0 ? "provider_acknowledged" : state);
   cJSON_AddStringToObject(envelope, "tool_result", result ? result : "");
   char *wrapped = cJSON_PrintUnformatted(envelope);
   free(result);
   cJSON_Delete(envelope);
   cJSON_Delete(request);
   cJSON_Delete(decision);
   cJSON_Delete(action_state.intent);
   action_state.intent = NULL;
   if (is_error)
      *is_error = !wrapped || (strcmp(state, "acknowledged") && strcmp(state, "effect_confirmed"));
   return wrapped ? wrapped : safe_strdup("error: action outcome unknown; reconcile before retry");
}

/* Reconciliation accepts only an owned receipt and material to be checked by
 * the resource owner. Public JSON cannot submit an outcome or object version. */
cJSON *action_receipt_command(cJSON *input)
{
   const request_context_t *ctx = request_context_get();
   const char *principal = request_context_session_actor(ctx);
   const char *sid = action_text(input, "session_id");
   const char *id = action_text(input, "action_id");
   const char *operation = action_text(input, "operation");
   if (!principal || !principal[0] || !sid[0] || !id[0] ||
       (strcmp(operation, "inspect") && strcmp(operation, "reconcile") &&
        strcmp(operation, "cancel")))
      return server_error_kind_json(SERVER_ERR_INVALID_ARGUMENT,
                                    "owned session, action and operation required", NULL);
   cJSON *request = cJSON_CreateObject();
   cJSON_AddStringToObject(request, "operation", "inspect");
   cJSON_AddStringToObject(request, "action_id", id);
   cJSON *result = action_store(principal, sid, request);
   cJSON_Delete(request);
   if (!result)
      return server_error_kind_json(SERVER_ERR_INVALID_ARGUMENT, "owned action receipt unavailable",
                                    NULL);
   if (!strcmp(operation, "inspect"))
      return result;
   const cJSON *receipt = cJSON_GetObjectItemCaseSensitive(result, "receipt");
   const cJSON *intent = cJSON_GetObjectItemCaseSensitive(receipt, "intent");
   const char *state = action_text(receipt, "state");
   if (!strcmp(operation, "cancel"))
   {
      request = cJSON_CreateObject();
      cJSON_AddStringToObject(request, "operation", "cancel");
      cJSON_AddStringToObject(request, "registry_class", action_text(intent, "action_class"));
      cJSON_AddItemToObject(request, "intent", cJSON_Duplicate(intent, 1));
      cJSON_Delete(result);
      result = action_store(principal, sid, request);
      cJSON_Delete(request);
      return result ? result
                    : server_error_kind_json(SERVER_ERR_INVALID_ARGUMENT,
                                             "action cancellation unavailable", NULL);
   }

   if (!strcmp(state, "effect_confirmed"))
      return result;
   if (strcmp(state, "dispatching") && strcmp(state, "outcome_unknown") &&
       strcmp(state, "acknowledged"))
   {
      cJSON_Delete(result);
      return server_error_kind_json(SERVER_ERR_INVALID_ARGUMENT,
                                    "action has no dispatched effect to reconcile", NULL);
   }
   cJSON *arguments = cJSON_ParseWithOpts(action_text(input, "arguments_json"), NULL, 1);
   cJSON *probe = cJSON_CreateObject(), *caller = cJSON_CreateObject();
   cJSON_AddBoolToObject(caller, "authenticated", 1);
   cJSON_AddStringToObject(caller, "principal", ctx->principal);
   cJSON_AddStringToObject(probe, "tool", action_text(intent, "tool"));
   cJSON_AddStringToObject(probe, "directory", action_text(input, "directory"));
   cJSON_AddStringToObject(probe, "destination", action_text(intent, "destination"));
   cJSON_AddStringToObject(probe, "payload_sha256", action_text(intent, "payload_sha256"));
   cJSON_AddItemToObject(probe, "arguments", arguments ? arguments : cJSON_CreateNull());
   cJSON *verification = aimee_module_command_call_context(AIMEE_TOOLS_EVENT_ACTION_RESOURCE,
                                                           AIMEE_TOOLS_STAGE_ACTION_RESOURCE,
                                                           "verify", probe, caller);
   cJSON_Delete(probe);
   cJSON_Delete(caller);
   if (strcmp(action_text(verification, "state"), "effect_confirmed") ||
       strcmp(action_text(verification, "destination"), action_text(intent, "destination")) ||
       strcmp(action_text(verification, "payload_sha256"), action_text(intent, "payload_sha256")) ||
       !action_text(verification, "object_version")[0])
   {
      cJSON_Delete(verification);
      cJSON_AddStringToObject(result, "reconciliation",
                              "exact effect unverified; receipt unchanged");
      return result;
   }
   request = cJSON_CreateObject();
   cJSON_AddStringToObject(request, "operation", "reconcile");
   cJSON_AddStringToObject(request, "registry_class", action_text(intent, "action_class"));
   cJSON_AddItemToObject(request, "intent", cJSON_Duplicate(intent, 1));
   cJSON *outcome = cJSON_CreateObject();
   const char *fields[] = {"state", "destination", "payload_sha256", "object_version"};
   for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); i++)
      cJSON_AddStringToObject(outcome, fields[i], action_text(verification, fields[i]));
   cJSON_AddStringToObject(outcome, "evidence_ref", action_text(verification, "object_version"));
   cJSON_AddItemToObject(request, "outcome", outcome);
   cJSON_Delete(verification);
   cJSON_Delete(result);
   result = action_store(principal, sid, request);
   cJSON_Delete(request);
   if (result)
      cJSON_AddStringToObject(result, "completion_claim",
                              cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(result, "allowed"))
                                  ? "effect_confirmed"
                                  : "outcome_unknown");
   return result ? result
                 : server_error_kind_json(SERVER_ERR_INVALID_ARGUMENT,
                                          "reconciliation owner unavailable", NULL);
}

int handle_action_receipt(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   (void)ctx;
   return server_send_ok(conn, action_receipt_command(req));
}
