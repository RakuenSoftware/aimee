#include "json_fluent.h"
#include "module_commands.h"
#include <ouroboros/runtime.h>
#include <aimee/audit/instance_identity.h>
#include "aimee.h"
#include "aimee_home.h"
#include "agent_exec.h"
#include "config.h"
#include "config_client.h"
#include "config_database.h"
#include "modules/kb/c/code_index.h"
#include "modules/kb/c/kb_store.h"
#include "kb_witness_cadence.h"
#include "managed_server_identity_install.h"
#include "kb_auth_oidc.h"
#include "kb_oidc_jwks_fleet.h"
#include "kb_identity.h"
#include "modules/kb/c/kb_store_tenant.h"
#include "team.h"
#include "membership.h"
#include "kb_insights_util.h"
#include "org_budget.h"
#include "org_rate.h"
#include "org_egress.h"
#include "org_telemetry.h"
#include "org_model_catalog.h"
#include "org_vault_key_use.h"
#include "org_spend.h"
#include "project.h"
#include "kb_enroll.h"
#include "kb_http.h"
#include "kb_metrics_listener.h"
#include "aimee/protocols/mcp/mcp_client_registry.h" /* host install:kb MCP plugins */
#include "kb_tls.h"
#include "kb_sidecar_identity.h"
#include "kb_paths.h"
#include "kb_service.h"
#include "kb_service_kb.h"
#include "kb_admin_cmds.h"
#include "kb_tenancy_cli.h"
#include "log.h"
#include "lifecycle.h"
#include "embedder_probe.h"
#include "shutdown_forensics.h"
#include "util.h"
#include "cJSON.h"
#include "memory.h"
#include "modules/kb/c/vault_pg.h" /* vault_pg_backend + vault_store_set_backend (kb vault bind) */
#include "kb/kb_vault_policy.h"    /* kb_vault_policy_select (custody selection, P7 §3) */
#include "kb/kb_management_runtime.h"
#include "kb/kb_vault_operator_runtime.h"
#include "kb_vault_operator_status.h"
#include "kb/kb_vault_rotation_cli.h"
#include "kb/kb_vault_rotation_worker.h"
#include "kb_vault_tpm_runtime_lock.h"
#include "modules/kb/c/kb_audit_worm.h"
#include "modules/kb/c/vault_operator_status_runtime.h"
#include "vault_content_privacy.h"
#include "vault_server_key.h"         /* startup durable seal-epoch synchronization */
#include "vault_env_bootstrap.h"      /* first-boot credential env -> Vault */
#include "vault_config_bootstrap.h"   /* legacy config credential -> Vault */
#include "runtime_secret.h"           /* wipe Vault-sourced runtime cache at exit */
#include "kb_module_stage_adapters.h" /* process-module calls over aimee-kb's event bus */
#include "kb_obs_bus_adapter.h"       /* bus durability rows -> PostgreSQL WORM */
#include <aimee/audit/obs_bus.h>
#include "log.h" /* audit_log_open — KB memory-audit ledger */
#include <signal.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>

static kb_service_ctx_t g_ctx;

typedef struct
{
   kb_vault_activation_latch_t activation;
   kb_vault_operator_runtime_t runtime;
   kb_vault_operator_mutation_t mutation;
   int activation_initialized;
   int runtime_initialized;
   int mutation_initialized;
} kb_vault_operator_components_t;

static void kb_vault_operator_components_destroy(kb_vault_operator_components_t *components);

static int kb_vault_operator_components_init(kb_vault_operator_components_t *components,
                                             kb_store_vault_operator_runtime_t *database,
                                             kb_vault_tpm_runtime_lock_t *singleton)
{
   if (!components || !database || !singleton)
      return -1;
   memset(components, 0, sizeof(*components));
   if (kb_vault_activation_latch_init(&components->activation) != 0)
      return -1;
   components->activation_initialized = 1;
   if (kb_vault_operator_runtime_init(&components->runtime, database, singleton,
                                      &components->activation) != 0)
   {
      kb_vault_operator_components_destroy(components);
      return -1;
   }
   components->runtime_initialized = 1;
   kb_vault_operator_mutation_deps_t deps;
   memset(&deps, 0, sizeof(deps));
   kb_vault_operator_runtime_fill_deps(&components->runtime, &deps);
   if (kb_vault_operator_mutation_init(&components->mutation, &deps, &components->runtime) != 0)
   {
      kb_vault_operator_components_destroy(components);
      return -1;
   }
   components->mutation_initialized = 1;
   return 0;
}

static void kb_vault_operator_components_destroy(kb_vault_operator_components_t *components)
{
   if (!components)
      return;
   if (components->mutation_initialized)
      kb_vault_operator_mutation_destroy(&components->mutation);
   if (components->runtime_initialized)
      kb_vault_operator_runtime_destroy(&components->runtime);
   if (components->activation_initialized)
      kb_vault_activation_latch_destroy(&components->activation);
   memset(components, 0, sizeof(*components));
}

_Static_assert((int)KB_STORE_VAULT_STATE_SEALED_IDLE == (int)KB_VAULT_OPERATOR_STATE_SEALED_IDLE,
               "vault operator state wire mismatch");
_Static_assert((int)KB_STORE_VAULT_OPERATION_RECOVERY_REQUIRED ==
                   (int)KB_VAULT_OPERATOR_OPERATION_RECOVERY_REQUIRED,
               "vault operator operation wire mismatch");
_Static_assert((int)KB_STORE_VAULT_REMEDIATION_FINALIZE ==
                   (int)KB_VAULT_OPERATOR_REMEDIATION_FINALIZE,
               "vault operator remediation wire mismatch");

static int kb_vault_operator_provider_status(void *opaque, kb_store_vault_provider_status_t *out)
{
   (void)opaque;
   if (!out)
      return -1;
   switch (vault_custody_selected_local_status())
   {
   case VAULT_CUSTODY_LOCAL_AVAILABLE_SEALED:
      *out = KB_STORE_VAULT_PROVIDER_AVAILABLE_SEALED;
      return 0;
   case VAULT_CUSTODY_LOCAL_AVAILABLE_UNSEALED:
      *out = KB_STORE_VAULT_PROVIDER_AVAILABLE_UNSEALED;
      return 0;
   case VAULT_CUSTODY_LOCAL_UNAVAILABLE:
      *out = KB_STORE_VAULT_PROVIDER_UNAVAILABLE;
      return 0;
   case VAULT_CUSTODY_LOCAL_MALFORMED:
      *out = KB_STORE_VAULT_PROVIDER_MALFORMED;
      return 0;
   }
   return -1;
}

static int kb_vault_operator_project(kb_vault_operator_status_t *out, void *opaque)
{
   kb_store_vault_operator_runtime_t *runtime = opaque;
   kb_store_vault_operator_status_t status;
   int rc = kb_store_vault_operator_runtime_status(runtime, kb_vault_operator_provider_status, NULL,
                                                   &status);
   if (rc == KB_STORE_VAULT_OPERATOR_UNAVAILABLE || !out)
      return -1;
   memset(out, 0, sizeof(*out));
   out->state = (kb_vault_operator_state_t)status.state;
   out->operation_state = (kb_vault_operator_operation_state_t)status.snapshot.operation_state;
   out->remediation = (kb_vault_operator_remediation_t)status.remediation;
   out->flags = status.snapshot.operation_present ? 1u : 0u;
   out->seal_epoch = (uint64_t)status.snapshot.seal_epoch;
   out->control_fence = (uint64_t)status.snapshot.control_fence;
   out->old_generation = (uint64_t)status.snapshot.old_generation;
   out->new_generation = (uint64_t)status.snapshot.new_generation;
   out->last_opened_fence = (uint64_t)status.snapshot.last_opened_fence;
   memcpy(out->operation_id, status.snapshot.operation_id, sizeof(out->operation_id));
   return kb_vault_operator_status_validate(out) ? 0 : -1;
}

static int kb_vault_operator_service_project(kb_vault_operator_status_t *out, void *opaque)
{
   kb_vault_operator_components_t *components = opaque;
   return components && components->runtime_initialized
              ? kb_vault_operator_project(out, components->runtime.database)
              : -1;
}

static int kb_vault_operator_service_mutate(kb_vault_operator_opcode_t opcode,
                                            const uint8_t request_id[16], const uint8_t *secret,
                                            size_t secret_len, kb_vault_operator_result_t *result,
                                            void *opaque)
{
   kb_vault_operator_components_t *components = opaque;
   return components && components->mutation_initialized
              ? kb_vault_operator_mutation_execute(opcode, request_id, secret, secret_len, result,
                                                   &components->mutation)
              : -1;
}

static int kb_vault_operator_service_post_wipe(kb_vault_operator_opcode_t opcode,
                                               kb_vault_operator_result_t result, void *opaque)
{
   (void)opcode;
   (void)result;
   kb_vault_operator_components_t *components = opaque;
   return components && components->mutation_initialized
              ? kb_vault_operator_mutation_after_secret_wipe(&components->mutation)
              : -1;
}

static int kb_vault_operator_status_equal(const kb_store_vault_operator_status_t *a,
                                          const kb_store_vault_operator_status_t *b)
{
   return a && b && a->state == b->state && a->remediation == b->remediation &&
          a->provider == b->provider &&
          kb_store_vault_operator_snapshot_equal(&a->snapshot, &b->snapshot);
}

static int kb_cmd_tenancy_init_kb_store(void);

/* Org-vault credential rotation requests: filed here, performed by the daemon. */
static int kb_cmd_vault_rotation(int argc, char **argv)
{
   if (kb_cmd_tenancy_init_kb_store() != 0)
      return 1;
   kb_principal_t owner;
   kb_verify_result_t ovr;
   memset(&ovr, 0, sizeof(ovr));
   int rc = kb_principal_from_verify(&ovr, "", &owner) == 0
                ? kb_vault_rotation_cli(argc, argv, &owner)
                : 1;
   kb_store_shutdown();
   return rc;
}

static int kb_cmd_vault(int argc, char **argv)
{
   if (argc > 2 && kb_vault_rotation_cli_handles(argv[2]))
      return kb_cmd_vault_rotation(argc, argv);
   if (argc < 3)
   {
      fputs("Usage: aimee-kb vault status [--json]\n"
            "       aimee-kb vault start --request-id=<32-lowercase-hex> "
            "[--secret-stdin] [--json]\n"
            "       aimee-kb vault resume [--secret-stdin] [--json]\n"
            "       aimee-kb vault unseal [--secret-stdin] [--json]\n"
            "       aimee-kb vault rotate <team_id> <model_id> [--wait]\n"
            "       aimee-kb vault remediate <team_id> <rotation_id> [--wait]\n"
            "       aimee-kb vault rotations <team_id>\n",
            stderr);
      return KB_VAULT_OPERATOR_CLIENT_TRANSPORT_FAILURE;
   }

   int json = 0;
   int secret_stdin = 0;
   const char *request_text = NULL;
   for (int i = 3; i < argc; i++)
   {
      if (strcmp(argv[i], "--json") == 0 && !json)
         json = 1;
      else if (strcmp(argv[i], "--secret-stdin") == 0 && !secret_stdin)
         secret_stdin = 1;
      else if (strncmp(argv[i], "--request-id=", 13) == 0 && !request_text)
         request_text = argv[i] + 13;
      else
      {
         fprintf(stderr, "aimee-kb vault: invalid or duplicate option: %s\n", argv[i]);
         return KB_VAULT_OPERATOR_CLIENT_TRANSPORT_FAILURE;
      }
   }

   kb_vault_operator_status_t status;
   if (strcmp(argv[2], "status") == 0)
   {
      if (secret_stdin || request_text)
      {
         fputs("aimee-kb vault status: mutation options are not accepted\n", stderr);
         return KB_VAULT_OPERATOR_CLIENT_TRANSPORT_FAILURE;
      }
      kb_vault_operator_client_result_t client = kb_vault_operator_status_client(&status);
      if (client == KB_VAULT_OPERATOR_CLIENT_TRANSPORT_FAILURE)
      {
         fputs("aimee-kb vault status: operator status service unavailable\n", stderr);
         return client;
      }
      char output[768];
      if (kb_vault_operator_status_format(&status, json, output, sizeof(output)) < 0)
         return KB_VAULT_OPERATOR_CLIENT_TRANSPORT_FAILURE;
      fputs(output, stdout);
      return client;
   }

   kb_vault_operator_opcode_t opcode;
   uint8_t request_id[KB_VAULT_OPERATOR_REQUEST_ID_LEN];
   const uint8_t *request = NULL;
   if (strcmp(argv[2], "start") == 0)
   {
      opcode = KB_VAULT_OPERATOR_OPCODE_START;
      if (!request_text || kb_vault_operator_request_id_parse(request_text, request_id) != 0)
      {
         fputs("aimee-kb vault start: --request-id must be 32 lowercase hexadecimal bytes\n",
               stderr);
         return KB_VAULT_OPERATOR_CLIENT_TRANSPORT_FAILURE;
      }
      request = request_id;
   }
   else if (strcmp(argv[2], "resume") == 0)
      opcode = KB_VAULT_OPERATOR_OPCODE_RESUME;
   else if (strcmp(argv[2], "unseal") == 0)
      opcode = KB_VAULT_OPERATOR_OPCODE_UNSEAL;
   else
   {
      fprintf(stderr, "aimee-kb vault: unknown command: %s\n", argv[2]);
      return KB_VAULT_OPERATOR_CLIENT_TRANSPORT_FAILURE;
   }
   if (opcode != KB_VAULT_OPERATOR_OPCODE_START && request_text)
   {
      fputs("aimee-kb vault: --request-id is accepted only by start\n", stderr);
      return KB_VAULT_OPERATOR_CLIENT_TRANSPORT_FAILURE;
   }

   kb_vault_operator_result_t operation_result;
   kb_vault_operator_client_result_t client =
       kb_vault_operator_mutation_client(opcode, request, secret_stdin, &operation_result, &status);
   memset(request_id, 0, sizeof(request_id));
   if (client == KB_VAULT_OPERATOR_CLIENT_TRANSPORT_FAILURE)
   {
      fputs("aimee-kb vault: operator mutation service unavailable\n", stderr);
      return client;
   }
   char output[896];
   if (kb_vault_operator_mutation_format(operation_result, &status, json, output, sizeof(output)) <
       0)
      return KB_VAULT_OPERATOR_CLIENT_TRANSPORT_FAILURE;
   fputs(output, stdout);
   return client;
}

static void kb_signal_handler_info(int sig, siginfo_t *info, void *ucontext)
{
   (void)ucontext;
   (void)shutdown_forensics_record_signal("kb", sig, info, (time_t)g_ctx.start_time, 0, 0,
                                          g_ctx.worker_count);
   g_ctx.running = 0;
}

static void kb_install_signal_handlers(void)
{
   struct sigaction sa;
   memset(&sa, 0, sizeof(sa));
   sa.sa_sigaction = kb_signal_handler_info;
   sigemptyset(&sa.sa_mask);
   sa.sa_flags = SA_SIGINFO;
   sigaction(SIGINT, &sa, NULL);
   sigaction(SIGTERM, &sa, NULL);
#ifdef SIGHUP
   sigaction(SIGHUP, &sa, NULL);
#endif
   /* Ignore SIGPIPE: long-lived /v1 WebSocket streams write to client sockets
    * that may have gone away; a write to a closed peer must yield EPIPE, not
    * kill the process. (The request/response REST path never hit this because
    * the client reads the whole response before closing.) */
   signal(SIGPIPE, SIG_IGN);
}

/* Reapply host-owned embedding policy after an isolated migration session is
 * closed: lifecycle shutdown deliberately clears these process-local values. */
static void kb_configure_knowledge_store(void)
{
   kb_store_set_embedding_dim_default(config_embedder_dims_default());
   kb_store_set_embedding_dim(config_resolve_embedder_dims_current());
   kb_store_set_embedding_dim_pinned(config_embedder_dims_pinned_current());
   kb_store_set_embedder_model_id(config_embedder_model());
   embedder_probe_register(config_embedder_command_current(NULL));
}

/* The owner credential stays in the PostgreSQL module. Bootstrap applies only
 * KB-owned schema; normal service traffic acquires the separate runtime role. */
static int kb_bootstrap_postgres_resolve(cJSON *resp)
{
   kb_store_set_embedding_dim_default(config_embedder_dims_default());
   kb_store_set_embedding_dim(config_embedder_dims_current());
   int initialized = kb_store_init_migration() == 0;
   int schema_ok = 0, have_pg_trgm = 0;
   int ok = initialized && kb_store_health_probe(&schema_ok, &have_pg_trgm) == 0 && schema_ok &&
            have_pg_trgm;
   if (initialized)
      kb_store_shutdown();
   cJSON_AddStringToObject(resp, "status", ok ? "ok" : "error");
   cJSON_AddBoolToObject(resp, "knowledge_ready", ok);
   if (!ok)
      cJSON_AddStringToObject(
          resp, "message",
          "PostgreSQL knowledge bootstrap failed; provision the PostgreSQL module's "
          "runtime and migration credentials and run aimee init");
   return ok ? 0 : 1;
}

static int kb_bootstrap_postgres(int json_output)
{
   cJSON *resp = cJSON_CreateObject();

   (void)kb_bootstrap_postgres_resolve(resp);

   int ok = 0;
   cJSON *status = cJSON_GetObjectItemCaseSensitive(resp, "status");
   if (cJSON_IsString(status) && strcmp(status->valuestring, "ok") == 0)
      ok = 1;

   char *out = json_output ? cJSON_PrintUnformatted(resp) : cJSON_Print(resp);
   if (out)
   {
      puts(out);
      free(out);
   }
   cJSON_Delete(resp);
   return ok ? 0 : 1;
}

/* `aimee-kb enroll --host H --port N --scope S` — mint a one-time enrollment:
 * persist/reuse the internal CA, issue a single-use token, and print the
 * `aimee://` connection string an operator hands to a client. The CA + token
 * store live under the kb config dir, so the running server can later redeem the
 * token and existing enrollments survive a restart. */
static int kb_cmd_enroll(int argc, char **argv)
{
   const char *host = NULL;
   const char *scope = NULL;
   int port = 0;
   for (int i = 2; i < argc; i++)
   {
      if (strncmp(argv[i], "--host=", 7) == 0)
         host = argv[i] + 7;
      else if (strncmp(argv[i], "--port=", 7) == 0)
         port = atoi(argv[i] + 7);
      else if (strncmp(argv[i], "--scope=", 8) == 0)
         scope = argv[i] + 8;
      else
      {
         fprintf(stderr, "aimee-kb enroll: unknown argument: %s\n", argv[i]);
         return 1;
      }
   }
   if (!host || !host[0] || port <= 0 || port > 65535 || !scope || !scope[0])
   {
      /* --scope is REQUIRED. It used to default to "global", which has no ':'
       * and therefore mints an UNSCOPED certificate — the install owner, past
       * every administrative gate. A credential that powerful should never be
       * what you get for not passing a flag. */
      fprintf(stderr, "Usage: aimee-kb enroll --host=HOST --port=N --scope=SCOPE\n"
                      "  Mints a single-use enrollment token and prints the aimee:// "
                      "connection string\n"
                      "  for a client. HOST/PORT are the kb's externally reachable address.\n"
                      "\n"
                      "  SCOPE is required and decides how much the client may reach:\n"
                      "    <kind>:<id>   a scoped client, e.g. project:acme or "
                      "service:aimee-server\n"
                      "    a bare word   NO scope: the install owner, past every "
                      "administrative gate\n");
      return 1;
   }

   char conn[1024];
   if (kb_enroll_mint(kb_default_config_dir(), host, port, scope, conn, sizeof(conn)) != 0)
   {
      fprintf(stderr, "aimee-kb enroll: failed to mint enrollment (check CA and Vault custody)\n");
      return 1;
   }
   puts(conn);
   return 0;
}

/* Read the configured instance's retrieval result. Compare separate on/off
 * instances externally; a probe never changes live fusion policy. */
static int kb_run_fusion_probe(const char *query)
{
   cJSON *args = cJSON_CreateObject(), *response = NULL;
   if (!args || !cJSON_AddStringToObject(args, "operation", "fusion-probe") ||
       !cJSON_AddStringToObject(args, "query", query))
   {
      cJSON_Delete(args);
      return 1;
   }
   int rc = aimee_module_commands_dispatch_internal("memory.runtime", args, &response);
   cJSON_Delete(args);
   const cJSON *output = cJSON_GetObjectItemCaseSensitive(response, "output");
   if (rc <= 0 || strcmp(jo_cstr(response, "status"), "ok") || !cJSON_IsString(output))
   {
      cJSON_Delete(response);
      fprintf(stderr, "fusion probe: instance memory retrieval unavailable\n");
      return 1;
   }
   fputs(output->valuestring, stdout);
   cJSON_Delete(response);
   return 0;
}

int main(int argc, char **argv)
{
   if (argc > 1 && strcmp(argv[1], "--list-credential-env-names") == 0)
      return vault_env_print_credential_names() == 0 ? 0 : 1;

   if (argc == 2 && strcmp(argv[1], "--egress-vault-resource") == 0)
      return vault_env_egress_resource() == 0 ? 0 : 1;

   if (argc == 3 && strcmp(argv[1], "--egress-vault-secret") == 0)
   {
      if (vault_env_egress_parent_attest() != 0 || vault_env_bootstrap_init() < 0)
         return 1;
      int rc = vault_env_print_egress_credential(argv[2]);
      runtime_secret_clear();
      return rc == 0 ? 0 : 1;
   }

   /* A native launch follows the same disposable first-boot boundary as the
    * container entrypoint. unsetenv() alone can leave inherited bytes visible
    * in /proc/<pid>/environ, so a credential-bearing process may seal into
    * Vault but may not become the long-lived KB. The bootstrap helper itself is
    * already short-lived and therefore does not need to re-exec. */
   if (!(argc > 1 && (strcmp(argv[1], "--bootstrap-vault-env") == 0 ||
                      strcmp(argv[1], "--bootstrap-vault-stdin") == 0)))
   {
      int credential_env = vault_env_has_credential_environment();
      if (credential_env < 0)
      {
         fputs("aimee-kb: malformed credential environment name\n", stderr);
         return 1;
      }
      if (credential_env > 0)
      {
         if (vault_env_bootstrap_init_all() < 0 || vault_env_has_credential_environment() != 0)
         {
            runtime_secret_clear();
            fputs("aimee-kb: first-boot credential Vault bootstrap failed\n", stderr);
            return 1;
         }
         runtime_secret_clear();
         execvp(argv[0], argv);
         fprintf(stderr, "aimee-kb: clean-environment re-exec failed: %s\n", strerror(errno));
         return 1;
      }
   }

   /* The local file Vault is still bound here (before KB switches ordinary
    * tenant Vault operations to Postgres), so it can break the DB credential
    * bootstrap cycle and hydrate process memory without retaining env secrets. */
   if (vault_content_privacy_ready())
   {
      fputs("aimee-kb: private content custody unavailable\n", stderr);
      return 1;
   }
   if (vault_env_bootstrap_init_all() < 0)
   {
      fputs("aimee-kb: credential Vault bootstrap failed\n", stderr);
      return 1;
   }
   if (argc == 2 && strcmp(argv[1], "--bootstrap-vault-stdin") == 0 &&
       (vault_env_import_stream(stdin) < 0 || vault_env_bootstrap_init_all() < 0 ||
        vault_env_has_credential_environment() != 0))
   {
      runtime_secret_clear();
      fputs("aimee-kb: streamed credential Vault bootstrap failed\n", stderr);
      return 1;
   }
   if (vault_config_bootstrap_init() < 0)
   {
      fputs("aimee-kb: credential config Vault migration failed\n", stderr);
      return 1;
   }
   {
      char legacy_enroll[1024];
      int n = snprintf(legacy_enroll, sizeof(legacy_enroll), "%s/kb-enroll-tokens",
                       kb_default_config_dir());
      if (n <= 0 || (size_t)n >= sizeof(legacy_enroll) ||
          kb_enroll_store_migrate(legacy_enroll) != 0)
      {
         fputs("aimee-kb: enrollment credential Vault migration failed\n", stderr);
         return 1;
      }
   }
   (void)atexit(runtime_secret_clear);

   if (argc > 1 && (strcmp(argv[1], "--bootstrap-vault-env") == 0 ||
                    strcmp(argv[1], "--bootstrap-vault-stdin") == 0))
      return 0;

   if (argc == 2 && strcmp(argv[1], "--vault-llm-auth-configured") == 0)
   {
      char token[513];
      int present = runtime_secret_get("SYNTHESIS_API_KEY", token, sizeof(token));
      runtime_secret_wipe(token, sizeof(token));
      return present ? 0 : 1;
   }

   /* Subcommands (must precede the daemon flag loop). */
   if (argc > 1 && strcmp(argv[1], "enroll") == 0)
      return kb_cmd_enroll(argc, argv);
   if (argc > 1 && strcmp(argv[1], "managed-server-identity") == 0)
      return kb_cmd_managed_server_identity(argc, argv);
   if (argc > 1 && (strcmp(argv[1], "team") == 0 || strcmp(argv[1], "project") == 0 ||
                    strcmp(argv[1], "models") == 0))
      return kb_cmd_tenancy(argc, argv);
   if (argc > 1 && strcmp(argv[1], "spend") == 0)
      return kb_cmd_spend(argc, argv);
   if (argc > 1 && strcmp(argv[1], "budget") == 0)
      return kb_cmd_budget(argc, argv);
   if (argc > 1 && strcmp(argv[1], "rate") == 0)
      return kb_cmd_rate(argc, argv);
   if (argc > 1 && strcmp(argv[1], "telemetry") == 0)
      return kb_cmd_telemetry(argc, argv);
   if (argc > 1 && strcmp(argv[1], "vault") == 0)
      return kb_cmd_vault(argc, argv);

   log_level_t log_level = LOG_INFO;
   int bootstrap_postgres = 0;
   int json_output = 0;
   int http_port_override = -1; /* -1 = use config */
   kb_metrics_listener_config_t metrics_listener_config;
   kb_metrics_listener_config_from_env(&metrics_listener_config);
   const char *fusion_probe_query = NULL;

   for (int i = 1; i < argc; i++)
   {
      if (strncmp(argv[i], "--socket=", 9) == 0)
         ; /* deprecated/ignored: HTTP is now the only transport */
      else if (strncmp(argv[i], "--bg-socket=", 12) == 0)
         ; /* deprecated/ignored: HTTP is now the only transport */
      else if (strncmp(argv[i], "--fusion-probe=", 15) == 0)
         fusion_probe_query = argv[i] + 15;
      else if (strcmp(argv[i], "--bootstrap-postgres") == 0)
         bootstrap_postgres = 1;
      else if (strcmp(argv[i], "--json") == 0)
         json_output = 1;
      else if (strncmp(argv[i], "--http-port=", 12) == 0)
         http_port_override = atoi(argv[i] + 12);
      else if (kb_metrics_listener_config_parse_arg(&metrics_listener_config, argv[i]))
         ;
      else if (strncmp(argv[i], "--log-level=", 12) == 0)
      {
         if (log_parse_level(argv[i] + 12, &log_level) != 0)
         {
            fprintf(stderr, "aimee-kb: invalid log level: %s\n", argv[i] + 12);
            return 1;
         }
      }
      else if (strcmp(argv[i], "--version") == 0 || strcmp(argv[i], "-v") == 0)
      {
         fprintf(stdout, "aimee-kb %s\n", AIMEE_VERSION);
         return 0;
      }
      else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0)
      {
         static const char *usage =
             "Usage: aimee-kb [options]\n"
             "       aimee-kb enroll --host=HOST --port=N --scope=SCOPE\n"
             "                       Mint a one-time enrollment connection string for a client.\n"
             "                       SCOPE is required: '<kind>:<id>' scopes the client, a bare\n"
             "                       word mints the install owner.\n"
             "       aimee-kb vault status [--json]\n"
             "       aimee-kb vault start --request-id=<32-lowercase-hex> "
             "[--secret-stdin] [--json]\n"
             "       aimee-kb vault resume [--secret-stdin] [--json]\n"
             "       aimee-kb vault unseal [--secret-stdin] [--json]\n"
             "       aimee-kb team create|list|add-member|remove-member ...\n"
             "       aimee-kb project create|list|attribute ...\n"
             "       aimee-kb models list | models org add|set|remove|entitle|unentitle ...\n"
             "       aimee-kb budget set|show --team N ...\n"
             "       aimee-kb rate set|show --dim D --scope S ...\n"
             "       aimee-kb spend [--team N] [--since D] [--until D] [--json]\n"
             "       aimee-kb telemetry show|allow ...\n"
             "                       Run any of the above with no arguments for its own usage.\n"
             "                       See docs/ORG_GOVERNANCE.md.\n"
             "  --socket=PATH        (deprecated, ignored) Unix socket path\n"
             "  --bg-socket=PATH     (deprecated, ignored) Background-worker socket path\n"
             "  --http-port=N        TCP port for /v1/* REST API (required; default 0 = off)\n"
             "  --log-level=LEVEL    Log level: error, warn, info, debug (default: info)\n"
             "  --bootstrap-postgres      Provision/verify the configured KB_STORE Postgres "
             "database\n"
             "  --json               Emit JSON for bootstrap commands\n"
             "  --version            Print version\n"
             "  --help               Show this help\n";
         fputs(usage, stdout);
         kb_metrics_listener_print_usage();
         return 0;
      }
      else
      {
         fprintf(stderr, "aimee-kb: unknown option: %s\n", argv[i]);
         return 1;
      }
   }

   if (bootstrap_postgres)
      return kb_bootstrap_postgres(json_output);

   log_init(log_level);
   agent_http_init();
   kb_install_signal_handlers();

   /* Config is a required supervised Go process on the KB's existing event
    * bus. Bring up that bus before the first accessor, then wait only during
    * startup for the supervisor (already running in the entrypoint) to attach. */
   audit_log_open();
   if (aimee_instance_ensure_identity(kb_default_config_dir(), AIMEE_INSTANCE_KB,
                                      getenv("AIMEE_MODULE_RUNTIME_BIN")) != 0)
   {
      fputs("aimee-kb: first-boot identity is unavailable or conflicts with kb\n", stderr);
      return 1;
   }
   if (kb_obs_bus_configure() != 0 ||
       obs_bus_configure_daemon_module_runtime("kb", kb_default_config_dir()) != 0 ||
       obs_bus_start() != 0)
   {
      fputs("aimee-kb: module bus failed to start\n", stderr);
      audit_log_close();
      agent_http_cleanup();
      return 1;
   }
   if (!config_wait_ready(10000))
   {
      fprintf(stderr, "aimee-kb: config module unavailable: %s\n", config_client_last_error());
      obs_bus_stop();
      audit_log_close();
      agent_http_cleanup();
      return 1;
   }

   /* Copied out because kb_vault_tpm_runtime_identity hands BACK one of these
    * pointers (whichever wins over the env) and main holds it to the end. */
   char vault_tpm2_tcti[CONFIG_COPY_MAX];
   char vault_tpm2_nv_index[CONFIG_COPY_MAX];
   char vault_custody[CONFIG_COPY_MAX];
   config_vault_tpm2_tcti_copy(vault_tpm2_tcti, sizeof(vault_tpm2_tcti));
   config_vault_tpm2_nv_index_copy(vault_tpm2_nv_index, sizeof(vault_tpm2_nv_index));
   config_vault_custody_copy(vault_custody, sizeof(vault_custody));

   /* Install KB-owned module audit hooks. */
   kb_module_stage_adapters_configure();

   /* P7-D3a is an all-or-none service-manager contract. The listener fd and
    * pathname are fixed in the wire module; only activation and the dedicated
    * primary Postgres credential are environment-backed. */
   const char *vault_operator_enable = getenv("AIMEE_KB_VAULT_OPERATOR_ENABLED");
   const char *vault_orchestrator_url = getenv("AIMEE_KB_VAULT_ORCHESTRATOR_URL");
   int vault_operator_enabled = vault_operator_enable && strcmp(vault_operator_enable, "1") == 0;
   const char *vault_tpm2_effective_tcti = NULL;
   const char *vault_tpm2_effective_nv_index = NULL;
   kb_vault_tpm_runtime_identity(vault_tpm2_tcti, vault_tpm2_nv_index, &vault_tpm2_effective_tcti,
                                 &vault_tpm2_effective_nv_index);
   if ((vault_operator_enable && !vault_operator_enabled) ||
       (vault_operator_enabled != (vault_orchestrator_url && vault_orchestrator_url[0])))
   {
      fputs("aimee-kb: incomplete or invalid vault operator configuration\n", stderr);
      agent_http_cleanup();
      return 1;
   }
   if (vault_operator_enabled && strcmp(vault_custody, "tpm2") != 0)
   {
      fputs("aimee-kb: vault operator status requires TPM2 custody\n", stderr);
      agent_http_cleanup();
      return 1;
   }
   kb_vault_tpm_runtime_lock_t *vault_tpm_runtime_lock = NULL;
   kb_store_vault_operator_runtime_t vault_operator_runtime;
   memset(&vault_operator_runtime, 0, sizeof(vault_operator_runtime));
   int vault_operator_runtime_opened = 0;
   kb_vault_operator_service_t *vault_operator_service = NULL;
   kb_vault_operator_components_t vault_operator_components;
   memset(&vault_operator_components, 0, sizeof(vault_operator_components));
   kb_store_vault_operator_status_t vault_operator_startup_before;
   memset(&vault_operator_startup_before, 0, sizeof(vault_operator_startup_before));

   kb_configure_knowledge_store();
   /* S6: register the policy arms and install the bandit-backed sampler.
    * Without this nothing ever samples, and the registry only describes a
    * decision nobody makes. */
   kb_policy_arms_init();
   /* Runtime credentials and connection acquisition belong exclusively to the
    * PostgreSQL module. Schema provisioning is a separate owner operation. */

   /* KB_STORE owns project, workspace, and global knowledge for aimee-kb.
    *
    * Wait out a not-yet-ready Postgres on a bounded backoff instead of exiting
    * on the first failure. In a container/plugin deploy aimee-kb and its Postgres
    * come up as sibling services; Postgres is routinely still starting (or, as
    * seen on the smoothnas plugin runtime, started slightly later) when kb boots.
    * A hard exit here turns that ordinary startup race into a hard outage: the
    * process dies with KB_STORE reported "unavailable" and, absent an external
    * supervisor that restarts it, the kb stays down until a manual restart. The
    * retry is bounded, so a genuinely misconfigured/missing KB_STORE still surfaces as
    * a startup failure — just after giving a slow Postgres time to arrive. */
   {
      const int kb_store_max_attempts = 24; /* ~2 min at 5s spacing */
      const int kb_store_retry_secs = 5;
      int attempt = 1;
      while (kb_store_init_runtime() != 0)
      {
         /* A published installation can require newer KB schema even when
          * memory's own migrations have completed. Apply it in a separate
          * provider-owned migration session, close that authority, then verify
          * and serve exclusively through the supervised runtime role. */
         if (kb_store_init_migration() == 0)
         {
            kb_store_shutdown();
            kb_configure_knowledge_store();
            if (kb_store_init_runtime() == 0)
               break;
         }
         if (attempt >= kb_store_max_attempts)
         {
            fprintf(stderr, "aimee-kb: KB_STORE init failed after %d attempts (%ds)\n", attempt,
                    attempt * kb_store_retry_secs);
            agent_http_cleanup();
            return 1;
         }
         fprintf(stderr, "aimee-kb: KB_STORE not ready; retry %d/%d in %ds\n", attempt,
                 kb_store_max_attempts, kb_store_retry_secs);
         sleep(kb_store_retry_secs);
         attempt++;
      }
   }

   /* Instance custody stays local in both roles, including enrollment and
    * pre-database keys. Only tenant credentials use the organization store. */
   uint8_t instance_kek[VAULT_KEK_LEN];
   int vault_bound = vault_server_kek(instance_kek) == 0 &&
                     vault_store_bind_tenant_backend(&vault_pg_backend, instance_kek) == 0;
   OPENSSL_cleanse(instance_kek, sizeof(instance_kek));
   if (!vault_bound)
   {
      fputs("aimee-kb: instance Vault migration failed; refusing to start\n", stderr);
      kb_store_shutdown();
      agent_http_cleanup();
      return 1;
   }

   /* Every TPM2-custodied daemon takes the same NV-index singleton, including
    * deployments where D3 operator status is disabled. This closes the mixed
    * enabled/disabled race before custody initialization or any listener. */
   if (strcmp(vault_custody, "tpm2") == 0)
   {
      char lock_error[192] = "";
      if (kb_vault_tpm_runtime_lock_acquire(
              vault_tpm2_effective_tcti, vault_tpm2_effective_nv_index, &vault_tpm_runtime_lock,
              lock_error, sizeof(lock_error)) != KB_VAULT_TPM_RUNTIME_LOCK_OK ||
          kb_vault_tpm_runtime_lock_revalidate(vault_tpm_runtime_lock) !=
              KB_VAULT_TPM_RUNTIME_LOCK_OK)
      {
         fprintf(stderr, "aimee-kb: %s; refusing to start\n",
                 lock_error[0] ? lock_error : "TPM runtime singleton validation failed");
         kb_store_shutdown();
         kb_vault_tpm_runtime_lock_release(&vault_tpm_runtime_lock);
         agent_http_cleanup();
         return 1;
      }
   }

   /* Select the custody provider for the vault's server KEK (P10/P7 slice 3b).
    * `file` (default) keeps today's self-unsealing behavior; `mock` binds the
    * test/dev seal-barrier anchor; tpm2/pkcs11/kms are declared but unimplemented
    * and FAIL CLOSED here (never a silent fallback to a plaintext root). An unknown
    * vault.custody value is likewise rejected. */
   {
      char custody_err[160] = "";
      if (kb_vault_policy_select(vault_custody, custody_err, sizeof(custody_err)) != 0)
      {
         fprintf(stderr, "aimee-kb: %s\n", custody_err);
         kb_store_shutdown();
         kb_vault_tpm_runtime_lock_release(&vault_tpm_runtime_lock);
         agent_http_cleanup();
         return 1;
      }
   }

   {
      /* P7-witness-e2: a key-holding kb must have a working checkpoint signer
       * before serving, so org key use can never outrun the evidence that witnesses
       * it. No-op on a dev/no-live-key kb. */
      char witness_err[220] = "";
      if (kb_witness_boot_check(witness_err, sizeof(witness_err)) != 0)
      {
         fprintf(stderr, "aimee-kb: %s\n", witness_err);
         kb_store_shutdown();
         kb_vault_tpm_runtime_lock_release(&vault_tpm_runtime_lock);
         agent_http_cleanup();
         return 1;
      }
   }

   if (vault_operator_enabled)
   {
      char operator_error[256] = "";
      if (kb_vault_tpm_runtime_lock_revalidate(vault_tpm_runtime_lock) !=
              KB_VAULT_TPM_RUNTIME_LOCK_OK ||
          vault_seal() != 0)
      {
         fputs("aimee-kb: cannot establish sealed D3 operator startup state\n", stderr);
         kb_store_shutdown();
         kb_vault_tpm_runtime_lock_release(&vault_tpm_runtime_lock);
         agent_http_cleanup();
         return 1;
      }
#if defined(AIMEE_P7_D3_INTEGRATION_TEST_OVERRIDE)
      LOG_WARN("kb.vault", "P7-D3 integration-only loopback TPM override is ACTIVE");
      if (kb_store_kb_audit_append("integration", "aimee-kb", "vault.tpm.test_override", "p7-d3",
                                   "allow", "integration-only build flag active") != 0)
      {
         fputs("aimee-kb: cannot WORM-audit P7-D3 test override; refusing to start\n", stderr);
         kb_store_shutdown();
         kb_vault_tpm_runtime_lock_release(&vault_tpm_runtime_lock);
         agent_http_cleanup();
         return 1;
      }
#endif
      if (kb_store_vault_operator_runtime_open(&vault_operator_runtime, vault_orchestrator_url,
                                               operator_error, sizeof(operator_error)) !=
              KB_STORE_VAULT_OPERATOR_OK ||
          kb_store_vault_operator_runtime_status(
              &vault_operator_runtime, kb_vault_operator_provider_status, NULL,
              &vault_operator_startup_before) != KB_STORE_VAULT_OPERATOR_OK ||
          kb_vault_operator_startup_mode(
              (kb_vault_operator_state_t)vault_operator_startup_before.state) < 0)
      {
         fprintf(stderr, "aimee-kb: vault operator authority/status unavailable: %s\n",
                 operator_error[0] ? operator_error : "initial status failed");
         kb_store_vault_operator_runtime_close(&vault_operator_runtime);
         kb_store_shutdown();
         kb_vault_tpm_runtime_lock_release(&vault_tpm_runtime_lock);
         agent_http_cleanup();
         return 1;
      }
      vault_operator_runtime_opened = 1;
   }

   /* Diagnostic mode: probe instance retrieval and exit without
    * starting the service. */
   if (fusion_probe_query)
   {
      int rc = kb_run_fusion_probe(fusion_probe_query);
      if (vault_operator_runtime_opened)
         kb_store_vault_operator_runtime_close(&vault_operator_runtime);
      kb_store_shutdown();
      kb_vault_tpm_runtime_lock_release(&vault_tpm_runtime_lock);
      agent_http_cleanup();
      return rc;
   }

   /* Synchronize the in-process use barrier with durable primary control before
    * any service or worker can admit a key use. PKCS#11/KMS selection may have
    * already logged in and unsealed its provider; durable `sealed=true` always
    * wins and is forced into the provider before the epoch is installed. Any
    * read, seal, or initialization failure is terminal and gets one final
    * fail-closed seal attempt before process teardown. */
   {
      int64_t primary_epoch = 0;
      int primary_sealed = 0;
      int startup_tx = kb_store_vault_control_startup_begin(&primary_epoch, &primary_sealed) == 0;
      int startup_ok =
          startup_tx && primary_epoch > 0 && (primary_sealed == 0 || primary_sealed == 1);
      const char *startup_error = "vault control startup status invalid";
      if (startup_ok && primary_sealed && vault_seal() != 0)
      {
         startup_ok = 0;
         startup_error = "durable vault is sealed but custody seal failed";
      }
      if (startup_ok &&
          vault_primary_epoch_initialize((uint64_t)primary_epoch) != VAULT_MAINTENANCE_OK)
      {
         startup_ok = 0;
         startup_error = "vault primary seal epoch initialization failed";
      }
      if (startup_tx && kb_store_vault_control_startup_end(startup_ok) != 0)
      {
         startup_ok = 0;
         startup_error = "vault control startup transaction failed";
      }
      if (!startup_ok)
      {
         (void)vault_seal();
         fprintf(stderr, "aimee-kb: %s; refusing to start\n", startup_error);
         if (vault_operator_runtime_opened)
            kb_store_vault_operator_runtime_close(&vault_operator_runtime);
         kb_store_shutdown();
         kb_vault_tpm_runtime_lock_release(&vault_tpm_runtime_lock);
         agent_http_cleanup();
         return 1;
      }
   }

   if (vault_operator_enabled)
   {
      kb_store_vault_operator_status_t startup_after;
      memset(&startup_after, 0, sizeof(startup_after));
      if (kb_store_vault_operator_runtime_status(&vault_operator_runtime,
                                                 kb_vault_operator_provider_status, NULL,
                                                 &startup_after) != KB_STORE_VAULT_OPERATOR_OK ||
          !kb_vault_operator_status_equal(&vault_operator_startup_before, &startup_after) ||
          kb_vault_operator_startup_mode((kb_vault_operator_state_t)startup_after.state) < 0 ||
          kb_vault_tpm_runtime_lock_revalidate(vault_tpm_runtime_lock) !=
              KB_VAULT_TPM_RUNTIME_LOCK_OK ||
          kb_vault_operator_components_init(&vault_operator_components, &vault_operator_runtime,
                                            vault_tpm_runtime_lock) != 0 ||
          !(vault_operator_service = kb_vault_operator_service_start_mutations_ex(
                KB_VAULT_OPERATOR_LISTEN_FD, kb_vault_operator_service_project,
                kb_vault_operator_service_mutate, kb_vault_operator_service_post_wipe,
                &vault_operator_components)))
      {
         fputs("aimee-kb: vault operator post-epoch status/listener validation failed\n", stderr);
         kb_vault_operator_components_destroy(&vault_operator_components);
         kb_store_vault_operator_runtime_close(&vault_operator_runtime);
         vault_operator_runtime_opened = 0;
         kb_store_shutdown();
         kb_vault_tpm_runtime_lock_release(&vault_tpm_runtime_lock);
         agent_http_cleanup();
         return 1;
      }

      /* A sealed startup exposes only the fixed operator socket until one exact
       * mutation completes the durable open and publishes the activation latch. */
      if (kb_vault_operator_startup_mode((kb_vault_operator_state_t)startup_after.state) > 0)
      {
         LOG_INFO("kb.vault", "vault operator local mode active (state=%d)",
                  (int)startup_after.state);
         g_ctx.start_time = (uint64_t)time(NULL);
         g_ctx.running = 1;
         kb_vault_operator_status_t activated;
         memset(&activated, 0, sizeof(activated));
         while (g_ctx.running)
         {
            int wait_rc = kb_vault_activation_latch_wait(&vault_operator_components.activation, 200,
                                                         &activated);
            if (wait_rc < 0)
            {
               g_ctx.running = 0;
               break;
            }
            if (wait_rc > 0)
               break;
         }
         if (!g_ctx.running ||
             kb_vault_operator_mutation_activation_window_valid(
                 &vault_operator_components.mutation) != 0 ||
             kb_vault_operator_runtime_activation_validate(&vault_operator_components.runtime,
                                                           &activated) != 0 ||
             kb_vault_operator_mutation_activation_window_valid(
                 &vault_operator_components.mutation) != 0)
         {
            (void)vault_seal();
            kb_vault_operator_service_stop(vault_operator_service);
            vault_operator_service = NULL;
            kb_vault_operator_components_destroy(&vault_operator_components);
            kb_store_vault_operator_runtime_close(&vault_operator_runtime);
            vault_operator_runtime_opened = 0;
            embedder_probe_unregister();
            kb_store_shutdown();
            kb_vault_tpm_runtime_lock_release(&vault_tpm_runtime_lock);
            agent_http_cleanup();
            return g_ctx.running ? 1 : 0;
         }
      }
      if (kb_vault_operator_runtime_mark_general_serving(&vault_operator_components.runtime) != 0)
      {
         (void)vault_seal();
         kb_vault_operator_service_stop(vault_operator_service);
         vault_operator_service = NULL;
         kb_vault_operator_components_destroy(&vault_operator_components);
         kb_store_vault_operator_runtime_close(&vault_operator_runtime);
         vault_operator_runtime_opened = 0;
         kb_store_shutdown();
         kb_vault_tpm_runtime_lock_release(&vault_tpm_runtime_lock);
         agent_http_cleanup();
         return 1;
      }
      if (kb_vault_operator_mutation_mark_general_serving(&vault_operator_components.mutation) != 0)
      {
         (void)vault_seal();
         kb_vault_operator_service_stop(vault_operator_service);
         vault_operator_service = NULL;
         kb_vault_operator_components_destroy(&vault_operator_components);
         kb_store_vault_operator_runtime_close(&vault_operator_runtime);
         vault_operator_runtime_opened = 0;
         kb_store_shutdown();
         kb_vault_tpm_runtime_lock_release(&vault_tpm_runtime_lock);
         agent_http_cleanup();
         return 1;
      }
   }

#if defined(AIMEE_P2B_INTEGRATION_TEST_OVERRIDE)
   if (kb_egress_release_allowed())
   {
      LOG_WARN("kb.egress", "P2b integration-only egress override is ACTIVE");
      if (kb_store_kb_audit_append("integration", "aimee-kb", "egress.test_override", "p2b",
                                   "allow", "integration-only build flag active") != 0)
      {
         fprintf(stderr, "aimee-kb: cannot WORM-audit P2b test override; refusing to start\n");
         kb_vault_operator_service_stop(vault_operator_service);
         vault_operator_service = NULL;
         kb_vault_operator_components_destroy(&vault_operator_components);
         if (vault_operator_runtime_opened)
            kb_store_vault_operator_runtime_close(&vault_operator_runtime);
         kb_store_shutdown();
         kb_vault_tpm_runtime_lock_release(&vault_tpm_runtime_lock);
         agent_http_cleanup();
         return 1;
      }
   }
#endif

   /* Hidden directories (`.git`, `.aimee`, `.worktrees`, etc.) hold
    * dotfile state, not source code, so they are never indexed. The
    * scanner enforces this at find-time (src/index.c:135); this startup
    * purge cleans up rows from projects that registered before that
    * guard. No-op once the index is clean. */
   {
      int purged = kb_store_code_index_purge_hidden_pollution();
      if (purged > 0)
         LOG_INFO("kb_index", "purged %d hidden-dir index rows on startup", purged);
   }

   if (kb_service_init(&g_ctx) != 0)
   {
      kb_vault_operator_service_stop(vault_operator_service);
      vault_operator_service = NULL;
      kb_vault_operator_components_destroy(&vault_operator_components);
      if (vault_operator_runtime_opened)
         kb_store_vault_operator_runtime_close(&vault_operator_runtime);
      kb_store_shutdown();
      kb_vault_tpm_runtime_lock_release(&vault_tpm_runtime_lock);
      agent_http_cleanup();
      return 1;
   }
   g_ctx.worker_count = config_kb_connection_workers();

   int http_port = http_port_override >= 0 ? http_port_override : config_kb_api_http_port();
   if (http_port <= 0)
   {
      kb_service_shutdown(&g_ctx);
      kb_vault_operator_service_stop(vault_operator_service);
      vault_operator_service = NULL;
      kb_vault_operator_components_destroy(&vault_operator_components);
      if (vault_operator_runtime_opened)
         kb_store_vault_operator_runtime_close(&vault_operator_runtime);
      kb_store_shutdown();
      kb_vault_tpm_runtime_lock_release(&vault_tpm_runtime_lock);
      agent_http_cleanup();
      fprintf(stderr,
              "aimee-kb: HTTP is the only transport; set --http-port=N or kb_api_http_port\n");
      return 1;
   }
   /* Register the BYO OIDC/JWT verifier from the environment (no-op unless
    * AIMEE_KB_OIDC_JWKS_FILE is set) before the listener accepts requests.
    * Additive: the owner kb-token verifier stays active regardless. */
   if (kb_oidc_register_from_env() != 0)
      LOG_WARN("kb_http", "OIDC verifier config present but invalid; OIDC auth disabled");
   /* Fleet-wide JWKS (I10): prefer the shared Postgres key set over the per-instance
    * file so all stateless kb instances agree on trusted keys and IdP rotation
    * converges within the bounded refresh. Falls back to the file when no PG rows. */
   kb_oidc_jwks_fleet_enable();
   if (vault_tpm_runtime_lock &&
       kb_vault_tpm_runtime_lock_revalidate(vault_tpm_runtime_lock) != KB_VAULT_TPM_RUNTIME_LOCK_OK)
   {
      fputs("aimee-kb: TPM runtime singleton lost before listener activation\n", stderr);
      kb_service_shutdown(&g_ctx);
      kb_vault_operator_service_stop(vault_operator_service);
      vault_operator_service = NULL;
      kb_vault_operator_components_destroy(&vault_operator_components);
      if (vault_operator_runtime_opened)
         kb_store_vault_operator_runtime_close(&vault_operator_runtime);
      kb_store_shutdown();
      kb_vault_tpm_runtime_lock_release(&vault_tpm_runtime_lock);
      agent_http_cleanup();
      return 1;
   }
   if (kb_management_runtime_start() != 0)
   {
      fprintf(stderr, "aimee-kb: invalid management runtime configuration; refusing to start\n");
      kb_service_shutdown(&g_ctx);
      kb_vault_operator_service_stop(vault_operator_service);
      vault_operator_service = NULL;
      kb_vault_operator_components_destroy(&vault_operator_components);
      if (vault_operator_runtime_opened)
         kb_store_vault_operator_runtime_close(&vault_operator_runtime);
      kb_store_shutdown();
      kb_vault_tpm_runtime_lock_release(&vault_tpm_runtime_lock);
      agent_http_cleanup();
      return 1;
   }
   if (kb_metrics_listener_start_from_runtime(&metrics_listener_config) != 0)
   {
      fprintf(stderr,
              "aimee-kb: invalid observability listener or TLS/authentication configuration\n");
      kb_management_runtime_stop();
      kb_service_shutdown(&g_ctx);
      kb_vault_operator_service_stop(vault_operator_service);
      vault_operator_service = NULL;
      kb_vault_operator_components_destroy(&vault_operator_components);
      if (vault_operator_runtime_opened)
         kb_store_vault_operator_runtime_close(&vault_operator_runtime);
      obs_bus_stop();
      kb_store_shutdown();
      kb_vault_tpm_runtime_lock_release(&vault_tpm_runtime_lock);
      audit_log_close();
      agent_http_cleanup();
      return 1;
   }
   char kb_http_bearer[4096] = "";
   (void)runtime_secret_get("AIMEE_KB_API_BEARER_TOKEN", kb_http_bearer, sizeof(kb_http_bearer));
   int kb_http_start_rc = kb_http_start(http_port, kb_http_bearer);
   runtime_secret_wipe(kb_http_bearer, sizeof(kb_http_bearer));
   if (kb_http_start_rc != KB_HTTP_START_OK)
   {
      if (kb_http_start_rc == KB_HTTP_START_ADDRESS_IN_USE)
         LOG_WARN("kb_http", "HTTP listener port %d is already in use", http_port);
      else
         LOG_ERROR("kb_http", "HTTP listener failed on %d (result=%d)", http_port,
                   kb_http_start_rc);
      kb_metrics_listener_stop();
      kb_management_runtime_stop();
      kb_service_shutdown(&g_ctx);
      kb_vault_operator_service_stop(vault_operator_service);
      vault_operator_service = NULL;
      kb_vault_operator_components_destroy(&vault_operator_components);
      if (vault_operator_runtime_opened)
         kb_store_vault_operator_runtime_close(&vault_operator_runtime);
      obs_bus_stop();
      kb_store_shutdown();
      kb_vault_tpm_runtime_lock_release(&vault_tpm_runtime_lock);
      audit_log_close();
      agent_http_cleanup();
      /* A second instance may yield without making an on-failure supervisor restart-loop.
       * Security/configuration and system failures must remain visible to operators. */
      return kb_http_start_rc == KB_HTTP_START_ADDRESS_IN_USE ? 0 : 1;
   }

   /* Now that this instance owns the port, boot the MCP plugins this kb HOSTS
    * (config install: kb) so their tools are live for the first federated
    * tools/list. Boot filters by install target — a no-op when none are
    * configured. Each plugin is OSV-scanned at startup (same gate as the server
    * path; see kb_mcp_osv_stub.c). Torn down after kb_http_stop() below. */
   (void)mcp_client_registry_boot(CONFIG_MCP_INSTALL_KB);

   /* Synthesis sidecar identities. Issued here because the deployment order is
    * server, wizard, kb, then the sidecar: minting at kb startup means the material
    * exists before anything can ask for it, with no extra route and no ordering to
    * coordinate. Idempotent, and only when a sidecar host is configured -- an
    * external or absent synthesis provider needs none of this. */
   {
      const char *llm_host = getenv("AIMEE_LLM_HOST");
      if (llm_host && llm_host[0])
      {
         if (kb_synthesis_identity_ensure(kb_default_config_dir(), llm_host) != 0)
            LOG_WARN("kb_sidecar_identity",
                     "could not provision synthesis mTLS identities for %s; the sidecar "
                     "will refuse to start until this succeeds",
                     llm_host);
      }
   }

   /* Embedder sidecar identities, on the same terms and for the same reason. Keyed on
    * its own env var rather than on EMBEDDER_MODEL: the model name says WHAT to embed
    * with, which is equally satisfied by an external endpoint over plain HTTPS, while
    * this says a sidecar container exists on the aimee network to issue for. */
   {
      const char *embedder_host = getenv("AIMEE_EMBEDDER_HOST");
      if (embedder_host && embedder_host[0])
      {
         if (kb_embedder_identity_ensure(kb_default_config_dir(), embedder_host) != 0)
            LOG_WARN("kb_sidecar_identity",
                     "could not provision embedder mTLS identities for %s; the sidecar "
                     "will refuse to start until this succeeds",
                     embedder_host);
      }
   }

   /* Optional distributed-mode mTLS listener (every request presents a CA-issued
    * client cert; scope comes from the cert). Enabled by AIMEE_KB_MTLS_PORT. */
   {
      const char *mtls_port_s = getenv("AIMEE_KB_MTLS_PORT");
      if (mtls_port_s && mtls_port_s[0])
      {
         int mport = atoi(mtls_port_s);
         const char *mhost = getenv("AIMEE_KB_MTLS_HOST");
         if (!mhost || !mhost[0])
            mhost = "localhost";
         if (kb_mtls_start(mport, kb_default_config_dir(), mhost) != 0)
            LOG_WARN("kb_mtls", "failed to start mTLS listener on port %d", mport);
         /* Zero-config bootstrap: when asked (AIMEE_KB_EMIT_ENROLL), mint a
          * one-time connection string and log it on startup so an operator can
          * read it from the container logs and hand it to a client. */
         else if (getenv("AIMEE_KB_EMIT_ENROLL"))
         {
            const char *scope = getenv("AIMEE_KB_EMIT_SCOPE");
            char conn[1024];
            if (kb_enroll_mint(kb_default_config_dir(), mhost, kb_mtls_bound_port(),
                               (scope && scope[0]) ? scope : "global", conn, sizeof(conn)) == 0)
               LOG_INFO("kb_mtls", "enrollment connection string: %s", conn);
            else
               LOG_WARN("kb_mtls", "failed to mint enrollment connection string");
         }
      }
   }

   /* Org-vault credential rotation: filed by `aimee-kb vault rotate`, driven
    * here because only the daemon holds custody and the selected key policy. */
   if (kb_vault_rotation_worker_start() != 0)
      LOG_WARN("kb.vault.rotation", "failed to start the credential rotation worker");

   (void)shutdown_forensics_record_unclean_exits();
   (void)shutdown_forensics_mark_started("kb", (time_t)g_ctx.start_time);
   /* P2b recovery owns stale dispatch leases; bounded batches keep startup and
    * periodic work predictable while the SQL advisory lock makes it singleton. */
   {
      int64_t recovered = 0;
      do
      {
         recovered = 0;
      } while (kb_store_org_egress_recover(100, &recovered) == 0 && recovered == 100);
   }
   kb_store_lease_release_idle();
   time_t next_egress_recovery = time(NULL) + 5;
   /* HTTP listener runs on its own thread; block here until a signal
    * (SIGINT/SIGTERM/SIGHUP) flips running, then tear down. */
   while (g_ctx.running)
   {
      time_t now = time(NULL);
      if (now >= next_egress_recovery)
      {
         int64_t recovered = 0;
         (void)kb_store_org_egress_recover(100, &recovered);
         next_egress_recovery = now + 5;
      }
      kb_management_runtime_tick((int64_t)now);
      kb_witness_cadence_tick(now); /* P7-witness-e2: periodic checkpoint cadence */
      /* Main-thread maintenance leases lazily from the KB_STORE pool. Return the
       * lease before sleeping so the daemon does not pin one member forever. */
      kb_store_lease_release_idle();
      struct timespec ts = {.tv_sec = 0, .tv_nsec = 200L * 1000 * 1000};
      nanosleep(&ts, NULL);
   }
   int rc = 0;
   kb_mtls_stop();
   kb_metrics_listener_stop();
   kb_http_stop();
   mcp_client_registry_shutdown(); /* stop kb-hosted MCP plugins (install: kb) */
   obs_bus_stop();
   kb_management_runtime_stop();
   kb_vault_rotation_worker_stop();
   kb_service_shutdown(&g_ctx);
   kb_vault_operator_service_stop(vault_operator_service);
   vault_operator_service = NULL;
   kb_vault_operator_components_destroy(&vault_operator_components);
   if (vault_operator_runtime_opened)
      kb_store_vault_operator_runtime_close(&vault_operator_runtime);
   (void)shutdown_forensics_mark_stopped("kb", getpid());
   embedder_probe_unregister(); /* §2b: deregister the probe before kb_store_shutdown */
   kb_store_shutdown();
   kb_vault_tpm_runtime_lock_release(&vault_tpm_runtime_lock);
   audit_log_close();
   agent_http_cleanup();
   return rc == 0 ? 0 : 1;
}
