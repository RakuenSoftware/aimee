/* kb_admin_cmds.c: operator/admin CLI subcommands split out of kb_main.c. */
#include "kb_admin_cmds.h"

#include "aimee.h"
#include "cJSON.h"
#include "config.h"
#include "config_database.h"
#include "kb_identity.h"
#include "kb_insights_util.h"
#include "kb_tenancy_cli.h"
#include "managed_server_identity_install.h"
#include "membership.h"
#include "modules/kb/c/kb_store.h"
#include "modules/kb/c/kb_store_tenant.h"
#include "org_budget.h"
#include "org_model_catalog.h"
#include "org_rate.h"
#include "org_spend.h"
#include "org_telemetry.h"
#include "project.h"
#include "team.h"
#include "util.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Operator-facing tenancy CLI on the kb host (P1 slice 4):
 *   aimee-kb team create <name>
 *   aimee-kb team list
 *   aimee-kb team add-member <team_id> <identity_key> [--default]
 *   aimee-kb team remove-member <team_id> <identity_key>
 *   aimee-kb project create <team_id> <name> [team-open|restricted]
 *   aimee-kb project list [team_id]
 *   aimee-kb project attribute <code_project> <kb_project_id>
 * Runs in-process against KB_STORE as the 'owner' (bootstrap) principal, so an operator
 * with the kb DB credential can manage tenancy without a running listener. (The
 * remote thin-client `aimee team` needs human-actor forwarding to kb — P5.) */
int kb_cmd_tenancy_init_kb_store(void)
{
   kb_store_set_embedding_dim_default(config_embedder_dims_default());
   kb_store_set_embedding_dim(config_embedder_dims_current());
   /* Tenant entry delegates canonical key construction to the identity owner.
    * Daemon startup registers this through module-stage setup, which CLI
    * subcommands intentionally do not run. Register the narrow adapter here so
    * owner/team operations do not fail closed before their first SQL statement. */
   aimee_kb_store_register_identity_key_provider(kb_identity_key_from_fields);
   /* These commands read a deployment somebody else is running. Applying the
    * schema from here races the daemon's own pass, and Postgres answers "tuple
    * concurrently updated", which surfaced below as "KB_STORE not reachable" against a
    * KB that was reachable and healthy. Verify instead. */
   kb_store_set_schema_readonly(1);
   if (kb_store_init_configured() != 0)
   {
      fputs("aimee-kb: KB_STORE not reachable (check the Vault connection credential)\n", stderr);
      return -1;
   }
   return 0;
}

static int kb_parse_unsigned(const char *text, unsigned long long max, unsigned long long *out)
{
   if (!text || !text[0] || !out)
      return -1;
   char *end = NULL;
   errno = 0;
   unsigned long long value = strtoull(text, &end, 10);
   if (errno || !end || *end || value > max)
      return -1;
   *out = value;
   return 0;
}

int kb_cmd_managed_server_identity(int argc, char **argv)
{
   if (argc < 3 || strcmp(argv[2], "install") != 0)
   {
      fputs("Usage: aimee-kb managed-server-identity install --server-home=PATH "
            "--host=HOST --port=N --endpoint=URL --uid=N [--member=USER] [--force]\n"
            "  --member enroll the managed appliance's PAM operator into the server team\n"
            "  --force  re-issue the client certificate even when a stored identity\n"
            "           already matches this KB (repairs trust the KB no longer accepts)\n",
            stderr);
      return 1;
   }
   kb_managed_server_identity_install_options_t options = {0};
   int port_seen = 0, owner_seen = 0;
   unsigned long long owner = 0;
   for (int i = 3; i < argc; i++)
   {
      if (strncmp(argv[i], "--server-home=", 14) == 0 && !options.server_home)
         options.server_home = argv[i] + 14;
      else if (strncmp(argv[i], "--host=", 7) == 0 && !options.host)
         options.host = argv[i] + 7;
      else if (strncmp(argv[i], "--port=", 7) == 0 && !port_seen)
      {
         unsigned long long port = 0;
         port_seen = 1;
         if (kb_parse_unsigned(argv[i] + 7, 65535, &port) == 0)
            options.port = (int)port;
      }
      else if (strncmp(argv[i], "--endpoint=", 11) == 0 && !options.endpoint)
         options.endpoint = argv[i] + 11;
      else if (strncmp(argv[i], "--member=", 9) == 0 && !options.member && argv[i][9])
         options.member = argv[i] + 9;
      else if (strncmp(argv[i], "--uid=", 6) == 0 && !owner_seen)
      {
         owner_seen = 1;
         if (kb_parse_unsigned(argv[i] + 6, (unsigned long long)(uid_t)-1, &owner) != 0)
            owner_seen = -1;
      }
      else if (strcmp(argv[i], "--force") == 0 && !options.force)
         options.force = 1;
      else
      {
         fprintf(stderr, "aimee-kb managed-server-identity: invalid or duplicate option: %s\n",
                 argv[i]);
         return 1;
      }
   }
   if (!options.server_home || !options.host || !options.endpoint || options.port < 1 ||
       options.port > 65535 || owner_seen != 1)
   {
      fputs("aimee-kb managed-server-identity: incomplete install options\n", stderr);
      return 1;
   }
   options.owner = (uid_t)owner;
   int initialized = 0;
   for (int attempt = 0; attempt < 60 && !initialized; attempt++)
   {
      if (kb_cmd_tenancy_init_kb_store() == 0)
         initialized = 1;
      else
         sleep(1);
   }
   if (!initialized)
      return 1;
   int rc = kb_managed_server_identity_install(&options) == 0 ? 0 : 1;
   if (rc)
      fputs("aimee-kb managed-server-identity: install failed\n", stderr);
   kb_store_shutdown();
   return rc;
}

/* Operator-facing spend reporting CLI (P3b):
 *   aimee-kb spend --team X [--project Y] [--since YYYY-MM-DD] [--until YYYY-MM-DD] [--json]
 * Runs in-process against KB_STORE as the install owner principal (an org-admin, so the
 * SECURITY DEFINER org_spend_query()'s admin gate passes and --team may be omitted for
 * the org-wide report). Read-only. cost_usd is a NUMERIC string, never a float. */
int kb_cmd_spend(int argc, char **argv)
{
   int has_team = 0, has_project = 0, want_json = 0;
   int64_t team = 0, project = 0;
   const char *since = NULL, *until = NULL;
   for (int i = 1; i < argc; i++)
   {
      if (strcmp(argv[i], "--team") == 0 && i + 1 < argc)
      {
         team = strtoll(argv[++i], NULL, 10);
         has_team = 1;
      }
      else if (strcmp(argv[i], "--project") == 0 && i + 1 < argc)
      {
         project = strtoll(argv[++i], NULL, 10);
         has_project = 1;
      }
      else if (strcmp(argv[i], "--since") == 0 && i + 1 < argc)
         since = argv[++i];
      else if (strcmp(argv[i], "--until") == 0 && i + 1 < argc)
         until = argv[++i];
      else if (strcmp(argv[i], "--json") == 0)
         want_json = 1;
   }
   /* Default to a wide bounded window when unspecified (finance callers usually pass a
    * range; the reporting surface stays usable without one). */
   if (!since)
      since = "0001-01-01";
   if (!until)
      until = "9999-12-31";
   if (!kb_insights_date_valid(since) || !kb_insights_date_valid(until))
   {
      fprintf(stderr, "aimee-kb: --since/--until must be valid YYYY-MM-DD dates\n");
      return 1;
   }
   if (strcmp(since, until) > 0)
   {
      fprintf(stderr, "aimee-kb: --since must be <= --until\n");
      return 1;
   }

   if (kb_cmd_tenancy_init_kb_store() != 0)
      return 1;
   kb_principal_t owner;
   kb_verify_result_t ovr;
   memset(&ovr, 0, sizeof(ovr));
   if (kb_principal_from_verify(&ovr, "", &owner) != 0)
   {
      kb_store_shutdown();
      return 1;
   }
   if (kb_store_tenant_scope_begin(&owner, 0) != 0)
   {
      fprintf(stderr, "aimee-kb: tenant scope failed (is this a hardened tier? run migrations)\n");
      kb_store_shutdown();
      return 1;
   }

   kb_store_org_spend_row_t rows[KB_STORE_SPEND_MAX_ROWS];
   int n = kb_store_org_spend_query(has_team, team, has_project, project, since, until, rows,
                                    (int)(sizeof(rows) / sizeof(rows[0])));
   if (n < 0)
      kb_store_tenant_scope_rollback(); /* the definer RAISEd (or a client-side TOOBIG) */
   else
      kb_store_tenant_scope_commit();

   int rc = 0;
   if (n < 0)
   {
      if (n == KB_STORE_SPEND_ERR_DENIED)
         fprintf(stderr, "aimee-kb: not authorized (org-admin or team-lead required)\n");
      else if (n == KB_STORE_SPEND_ERR_BADDATE)
         fprintf(stderr, "aimee-kb: invalid date range\n");
      else if (n == KB_STORE_SPEND_ERR_TOOBIG)
         fprintf(stderr,
                 "aimee-kb: report too large (>%d rows); narrow --team/--project/"
                 "--since/--until\n",
                 KB_STORE_SPEND_MAX_ROWS);
      else
         fprintf(stderr, "aimee-kb: spend query failed\n");
      rc = 1;
   }
   else if (want_json)
   {
      char *json = kb_insights_spend_json(has_team, (long long)team, has_project,
                                          (long long)project, since, until, rows, n);
      if (json)
      {
         printf("%s\n", json);
         free(json);
      }
      else
      {
         fprintf(stderr, "aimee-kb: response build failed\n");
         rc = 1;
      }
   }
   else
   {
      printf(
          "team\tproject\tmodel\tprompt\tcompletion\tcache_read\tcache_write\tcost_usd\tcalls\n");
      for (int i = 0; i < n; i++)
      {
         printf("%lld\t", (long long)rows[i].team_id);
         if (rows[i].has_project)
            printf("%lld", (long long)rows[i].project_id);
         else
            printf("-");
         printf("\t%s\t%lld\t%lld\t%lld\t%lld\t%s\t%lld\n", rows[i].billable_model,
                (long long)rows[i].prompt_tokens, (long long)rows[i].completion_tokens,
                (long long)rows[i].cache_read_tokens, (long long)rows[i].cache_write_tokens,
                rows[i].cost_usd, (long long)rows[i].calls);
      }
   }
   kb_store_shutdown();
   return rc;
}

/* Operator-facing budget admin CLI (P4a):
 *   aimee-kb budget set --team X [--project Y] --period day|month --limit USD [--soft USD]
 *   aimee-kb budget show --team X [--project Y]
 * Runs in-process against KB_STORE as the install owner principal (an org-admin, so the
 * SECURITY DEFINER org_budget_set/show admin gate passes). Money is a NUMERIC string,
 * never a float. BUDGET ONLY (the rate limiter is P4b; the egress wiring is P2b). */
int kb_cmd_budget(int argc, char **argv)
{
   const char *sub = argc > 2 ? argv[2] : "";
   int has_project = 0;
   int64_t team = 0, project = 0;
   const char *period = NULL, *limit = NULL, *soft = NULL;
   int has_team = 0;
   for (int i = 3; i < argc; i++)
   {
      if (strcmp(argv[i], "--team") == 0 && i + 1 < argc)
      {
         team = strtoll(argv[++i], NULL, 10);
         has_team = 1;
      }
      else if (strcmp(argv[i], "--project") == 0 && i + 1 < argc)
      {
         project = strtoll(argv[++i], NULL, 10);
         has_project = 1;
      }
      else if (strcmp(argv[i], "--period") == 0 && i + 1 < argc)
         period = argv[++i];
      else if (strcmp(argv[i], "--limit") == 0 && i + 1 < argc)
         limit = argv[++i];
      else if (strcmp(argv[i], "--soft") == 0 && i + 1 < argc)
         soft = argv[++i];
   }
   if (strcmp(sub, "set") != 0 && strcmp(sub, "show") != 0)
   {
      fprintf(stderr, "Usage: aimee-kb budget set --team X [--project Y] --period day|month "
                      "--limit USD [--soft USD]\n"
                      "       aimee-kb budget show --team X [--project Y]\n");
      return 1;
   }
   if (!has_team || team <= 0)
   {
      fprintf(stderr, "aimee-kb: --team (positive integer) is required\n");
      return 1;
   }

   if (kb_cmd_tenancy_init_kb_store() != 0)
      return 1;
   kb_principal_t owner;
   kb_verify_result_t ovr;
   memset(&ovr, 0, sizeof(ovr));
   if (kb_principal_from_verify(&ovr, "", &owner) != 0)
   {
      kb_store_shutdown();
      return 1;
   }
   if (kb_store_tenant_scope_begin(&owner, 0) != 0)
   {
      fprintf(stderr, "aimee-kb: tenant scope failed (is this a hardened tier? run migrations)\n");
      kb_store_shutdown();
      return 1;
   }

   int rc = 1;
   if (strcmp(sub, "set") == 0)
   {
      if (!period || (strcmp(period, "day") != 0 && strcmp(period, "month") != 0) || !limit)
      {
         fprintf(stderr, "aimee-kb: budget set needs --period day|month and --limit USD\n");
         kb_store_tenant_scope_rollback();
         kb_store_shutdown();
         return 1;
      }
      int64_t id = 0;
      int r = kb_store_org_budget_set(team, has_project, project, period, limit, soft, &id);
      if (r == 0)
      {
         printf("{\"id\":%lld,\"team\":%lld,", (long long)id, (long long)team);
         if (has_project)
            printf("\"project\":%lld,", (long long)project);
         printf("\"period\":\"%s\",\"limit_usd\":\"%s\"}\n", period, limit);
         rc = 0;
      }
      else if (r == KB_STORE_BUDGET_ERR_DENIED)
         fprintf(stderr, "budget set failed (not authorized — org-admin required)\n");
      else if (r == KB_STORE_BUDGET_ERR_RETRO)
         fprintf(stderr,
                 "budget set failed (retroactive reduction below committed spend+reserved)\n");
      else
         fprintf(stderr, "budget set failed\n");
   }
   else /* show */
   {
      kb_store_org_budget_row_t rows[KB_STORE_BUDGET_MAX_ROWS];
      int n = kb_store_org_budget_show(team, has_project, project, rows, KB_STORE_BUDGET_MAX_ROWS);
      if (n >= 0)
      {
         printf("team\tproject\tperiod\tperiod_id\tlimit_usd\tsoft_usd\tspend_usd\treserved_"
                "usd\tremaining_usd\n");
         for (int i = 0; i < n; i++)
         {
            printf("%lld\t", (long long)rows[i].team_id);
            if (rows[i].has_project)
               printf("%lld", (long long)rows[i].project_id);
            else
               printf("-");
            printf("\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n", rows[i].period, rows[i].period_id,
                   rows[i].limit_usd, rows[i].soft_limit_usd[0] ? rows[i].soft_limit_usd : "-",
                   rows[i].spend_usd, rows[i].reserved_usd, rows[i].remaining_usd);
         }
         rc = 0;
      }
      else if (n == KB_STORE_BUDGET_ERR_DENIED)
         fprintf(stderr, "budget show failed (not authorized — org-admin or team-lead required)\n");
      else
         fprintf(stderr, "budget show failed\n");
   }

   if (rc == 0)
   {
      if (kb_store_tenant_scope_commit() != 0)
      {
         fprintf(stderr, "aimee-kb: commit failed — the change was NOT persisted\n");
         rc = 1;
      }
   }
   else
      kb_store_tenant_scope_rollback();
   kb_store_shutdown();
   return rc;
}

/* Operator-facing rate-policy admin CLI (P4b):
 *   aimee-kb rate set --dim D --scope S --window SECS --max N
 *   aimee-kb rate show --dim D --scope S
 * Runs in-process against KB_STORE as the install owner principal (an org-admin, so the
 * SECURITY DEFINER org_rate_policy_set/show admin gate passes). RATE ONLY (the budget
 * core is P4a; the org_rate_check egress enforcement is P2b). */
int kb_cmd_rate(int argc, char **argv)
{
   const char *sub = argc > 2 ? argv[2] : "";
   const char *dim = NULL, *scope = NULL;
   int64_t window = 0, maxc = -1;
   int has_window = 0, has_max = 0;
   for (int i = 3; i < argc; i++)
   {
      if (strcmp(argv[i], "--dim") == 0 && i + 1 < argc)
         dim = argv[++i];
      else if (strcmp(argv[i], "--scope") == 0 && i + 1 < argc)
         scope = argv[++i];
      else if (strcmp(argv[i], "--window") == 0 && i + 1 < argc)
      {
         window = strtoll(argv[++i], NULL, 10);
         has_window = 1;
      }
      else if (strcmp(argv[i], "--max") == 0 && i + 1 < argc)
      {
         maxc = strtoll(argv[++i], NULL, 10);
         has_max = 1;
      }
   }
   if ((strcmp(sub, "set") != 0 && strcmp(sub, "show") != 0) || !dim || !scope)
   {
      fprintf(stderr, "Usage: aimee-kb rate set --dim team|project|cert|model|cred_slot --scope S "
                      "--window SECS --max N\n"
                      "       aimee-kb rate show --dim D --scope S\n");
      return 1;
   }

   if (kb_cmd_tenancy_init_kb_store() != 0)
      return 1;
   kb_principal_t owner;
   kb_verify_result_t ovr;
   memset(&ovr, 0, sizeof(ovr));
   if (kb_principal_from_verify(&ovr, "", &owner) != 0)
   {
      kb_store_shutdown();
      return 1;
   }
   if (kb_store_tenant_scope_begin(&owner, 0) != 0)
   {
      fprintf(stderr, "aimee-kb: tenant scope failed (is this a hardened tier? run migrations)\n");
      kb_store_shutdown();
      return 1;
   }

   int rc = 1;
   if (strcmp(sub, "set") == 0)
   {
      if (!has_window || window <= 0 || !has_max || maxc < 0)
      {
         fprintf(stderr, "aimee-kb: rate set needs --window >0 and --max >=0\n");
         kb_store_tenant_scope_rollback();
         kb_store_shutdown();
         return 1;
      }
      int64_t id = 0;
      int r = kb_store_org_rate_policy_set(dim, scope, window, maxc, &id);
      if (r == 0)
      {
         printf("{\"id\":%lld,\"dim\":\"%s\",\"scope\":\"%s\",\"window_seconds\":%lld,\"max_"
                "count\":%lld}\n",
                (long long)id, dim, scope, (long long)window, (long long)maxc);
         rc = 0;
      }
      else if (r == KB_STORE_RATE_ERR_DENIED)
         fprintf(stderr, "rate set failed (not authorized — org-admin required)\n");
      else
         fprintf(stderr, "rate set failed\n");
   }
   else /* show */
   {
      kb_store_org_rate_policy_t rows[KB_STORE_RATE_MAX_ROWS];
      int n = kb_store_org_rate_policy_show(dim, scope, rows, KB_STORE_RATE_MAX_ROWS);
      if (n >= 0)
      {
         printf("id\tdim\tscope\twindow_seconds\tmax_count\n");
         for (int i = 0; i < n; i++)
            printf("%lld\t%s\t%s\t%lld\t%lld\n", (long long)rows[i].id, rows[i].dim,
                   rows[i].scope_key, (long long)rows[i].window_seconds,
                   (long long)rows[i].max_count);
         rc = 0;
      }
      else if (n == KB_STORE_RATE_ERR_DENIED)
         fprintf(stderr, "rate show failed (not authorized — org-admin or team-lead required)\n");
      else
         fprintf(stderr, "rate show failed\n");
   }

   if (rc == 0)
   {
      if (kb_store_tenant_scope_commit() != 0)
      {
         fprintf(stderr, "aimee-kb: commit failed — the change was NOT persisted\n");
         rc = 1;
      }
   }
   else
      kb_store_tenant_scope_rollback();
   kb_store_shutdown();
   return rc;
}

/* aimee-kb telemetry {show, allow} — the P9a operator surface. `show` prints the
 * ingest allowlist + a Prometheus dump of the authoritative-state metrics; `allow`
 * upserts an allowlist entry (admin, WORM-audited). Acts as the install owner
 * (bootstrap admin), mirroring `aimee-kb rate`. */
int kb_cmd_telemetry(int argc, char **argv)
{
   const char *sub = argc > 2 ? argv[2] : "";
   const char *schema = NULL, *metrics = NULL;
   int enabled = 1;
   for (int i = 3; i < argc; i++)
   {
      if (strcmp(argv[i], "--schema") == 0 && i + 1 < argc)
         schema = argv[++i];
      else if (strcmp(argv[i], "--metrics") == 0 && i + 1 < argc)
         metrics = argv[++i];
      else if (strcmp(argv[i], "--disabled") == 0)
         enabled = 0;
   }
   if (strcmp(sub, "show") != 0 && strcmp(sub, "allow") != 0)
   {
      fprintf(stderr, "Usage: aimee-kb telemetry show\n"
                      "       aimee-kb telemetry allow --schema S --metrics a,b,c [--disabled]\n");
      return 1;
   }

   if (kb_cmd_tenancy_init_kb_store() != 0)
      return 1;
   kb_principal_t owner;
   kb_verify_result_t ovr;
   memset(&ovr, 0, sizeof(ovr));
   if (kb_principal_from_verify(&ovr, "", &owner) != 0)
   {
      kb_store_shutdown();
      return 1;
   }
   if (kb_store_tenant_scope_begin(&owner, 0) != 0)
   {
      fprintf(stderr, "aimee-kb: tenant scope failed (is this a hardened tier? run migrations)\n");
      kb_store_shutdown();
      return 1;
   }

   int rc = 1;
   if (strcmp(sub, "show") == 0)
   {
      kb_store_telemetry_allow_row_t rows[KB_STORE_TELEMETRY_ALLOW_MAX_ROWS];
      int n = kb_store_telemetry_allow_show(rows, KB_STORE_TELEMETRY_ALLOW_MAX_ROWS);
      if (n >= 0)
      {
         printf("event_schema\tenabled\tmetric_names\tupdated_at\n");
         for (int i = 0; i < n; i++)
            printf("%s\t%d\t%s\t%s\n", rows[i].event_schema, rows[i].enabled, rows[i].metric_names,
                   rows[i].updated_at);
         static org_metric_row_t mrows[KB_STORE_TELEMETRY_MAX_ROWS];
         int m = kb_store_metrics_snapshot(mrows, KB_STORE_TELEMETRY_MAX_ROWS);
         if (m >= 0)
         {
            static char buf[256 * 1024];
            if (org_telemetry_render_prom(mrows, m, buf, sizeof(buf)) >= 0)
            {
               printf("\n# --- /v1/metrics (Prometheus) ---\n");
               fputs(buf, stdout);
            }
            rc = 0;
         }
         else if (m == KB_STORE_TELEMETRY_ERR_DENIED)
            fprintf(stderr, "telemetry metrics failed (not authorized — org-admin required)\n");
         else
            fprintf(stderr, "telemetry metrics snapshot failed\n");
      }
      else if (n == KB_STORE_TELEMETRY_ERR_DENIED)
         fprintf(stderr, "telemetry show failed (not authorized — org-admin required)\n");
      else
         fprintf(stderr, "telemetry show failed\n");
   }
   else /* allow */
   {
      if (!schema || !metrics)
      {
         fprintf(stderr, "aimee-kb: telemetry allow needs --schema S --metrics a,b,c\n");
         kb_store_tenant_scope_rollback();
         kb_store_shutdown();
         return 1;
      }
      /* Build the Postgres array literal '{a,b,c}' from the comma list. Each name
       * must be a bounded [a-zA-Z0-9_:] identifier (no quoting/escaping needed). */
      char arr[1024];
      size_t o = 0;
      arr[o++] = '{';
      arr[o] = '\0';
      int first = 1, bad = 0;
      char tmp[1024];
      snprintf(tmp, sizeof(tmp), "%s", metrics);
      for (char *tok = strtok(tmp, ","); tok; tok = strtok(NULL, ","))
      {
         if (!org_telemetry_metric_name_valid(tok))
         {
            bad = 1;
            break;
         }
         size_t nl = strlen(tok);
         if (o + nl + 2 >= sizeof(arr))
         {
            bad = 1;
            break;
         }
         if (!first)
            arr[o++] = ',';
         memcpy(arr + o, tok, nl);
         o += nl;
         arr[o] = '\0';
         first = 0;
      }
      if (bad || first)
      {
         fprintf(stderr, "aimee-kb: each --metrics name must match [a-zA-Z0-9_:]{1,128}\n");
         kb_store_tenant_scope_rollback();
         kb_store_shutdown();
         return 1;
      }
      arr[o++] = '}';
      arr[o] = '\0';
      int r = kb_store_telemetry_allow(schema, arr, enabled);
      if (r == 0)
      {
         printf("{\"event_schema\":\"%s\",\"metric_names\":\"%s\",\"enabled\":%s}\n", schema, arr,
                enabled ? "true" : "false");
         rc = 0;
      }
      else if (r == KB_STORE_TELEMETRY_ERR_DENIED)
         fprintf(stderr, "telemetry allow failed (not authorized — org-admin required)\n");
      else
         fprintf(stderr, "telemetry allow failed\n");
   }

   if (rc == 0)
   {
      if (kb_store_tenant_scope_commit() != 0)
      {
         fprintf(stderr, "aimee-kb: commit failed — the change was NOT persisted\n");
         rc = 1;
      }
   }
   else
      kb_store_tenant_scope_rollback();
   kb_store_shutdown();
   return rc;
}

int kb_cmd_tenancy(int argc, char **argv)
{
   const char *group = argv[1]; /* "team" | "project" */
   const char *sub = argc > 2 ? argv[2] : "";
   if (kb_cmd_tenancy_init_kb_store() != 0)
      return 1;

   /* Act as the install owner (bootstrap admin). */
   kb_principal_t owner;
   kb_verify_result_t ovr;
   memset(&ovr, 0, sizeof(ovr));
   if (kb_principal_from_verify(&ovr, "", &owner) != 0)
      return 1;

   int rc_http = 1;
   if (kb_store_tenant_scope_begin(&owner, 0) != 0)
   {
      fprintf(stderr, "aimee-kb: tenant scope failed (is this a hardened tier? run migrations)\n");
      kb_store_shutdown();
      return 1;
   }

   if (strcmp(group, "team") == 0 && strcmp(sub, "create") == 0 && argc >= 4)
   {
      int64_t id = 0;
      if (kb_store_team_create(argv[3], "cli", &id) == 0)
      {
         printf("{\"id\":%lld,\"name\":\"%s\"}\n", (long long)id, argv[3]);
         rc_http = 0;
      }
      else
         fprintf(stderr, "create failed (not authorized or duplicate)\n");
   }
   else if (strcmp(group, "team") == 0 && strcmp(sub, "list") == 0)
   {
      kb_store_team_row_t rows[256];
      int n = kb_store_team_list(rows, 256);
      for (int i = 0; i < n; i++)
         printf("%lld\t%s\n", (long long)rows[i].id, rows[i].name);
      rc_http = (n < 0) ? 1 : 0;
   }
   else if (strcmp(group, "team") == 0 && strcmp(sub, "add-member") == 0 && argc >= 5)
   {
      int is_default = (argc >= 6 && strcmp(argv[5], "--default") == 0) ? 1 : 0;
      int64_t id = 0;
      rc_http = kb_store_membership_add(argv[4], strtoll(argv[3], NULL, 10), is_default, &id) == 0
                    ? 0
                    : 1;
      if (rc_http == 0)
         printf("ok\n");
      else
         fprintf(stderr, "add-member failed (not authorized)\n");
   }
   else if (strcmp(group, "team") == 0 && strcmp(sub, "remove-member") == 0 && argc >= 5)
   {
      rc_http = kb_store_membership_remove(argv[4], strtoll(argv[3], NULL, 10)) == 0 ? 0 : 1;
      if (rc_http == 0)
         printf("ok\n");
      else
         fprintf(stderr, "remove-member failed (not authorized)\n");
   }
   else if (strcmp(group, "project") == 0 && strcmp(sub, "create") == 0 && argc >= 5)
   {
      const char *mode = argc >= 6 ? argv[5] : "team-open";
      int64_t id = 0;
      if (kb_store_project_create(strtoll(argv[3], NULL, 10), argv[4], mode, "cli", &id) == 0)
      {
         printf("{\"id\":%lld,\"parent\":%s,\"name\":\"%s\"}\n", (long long)id, argv[3], argv[4]);
         rc_http = 0;
      }
      else
         fprintf(stderr, "project create failed (not authorized or bad access_mode)\n");
   }
   else if (strcmp(group, "project") == 0 && strcmp(sub, "list") == 0)
   {
      int64_t parent = argc >= 4 ? strtoll(argv[3], NULL, 10) : 0;
      kb_store_project_row_t rows[256];
      int n = kb_store_project_list(parent, rows, 256);
      for (int i = 0; i < n; i++)
         printf("%lld\t%lld\t%s\t%s\n", (long long)rows[i].id, (long long)rows[i].parent,
                rows[i].name, rows[i].access_mode);
      rc_http = (n < 0) ? 1 : 0;
   }
   else if (strcmp(group, "project") == 0 && strcmp(sub, "attribute") == 0 && argc == 5)
      rc_http = kb_tenancy_cli_project_attribute(argv[3], argv[4]);
   else if (strcmp(group, "models") == 0 && strcmp(sub, "list") == 0)
   {
      kb_store_model_catalog_row_t *rows = calloc(512, sizeof(*rows));
      int n = rows ? kb_store_model_catalog_list(rows, 512) : -1;
      for (int i = 0; i < n; i++)
         printf("%s\t%s\t%s\t%s\t%s\t%s\n", rows[i].model_id,
                rows[i].enabled ? "enabled" : "disabled", rows[i].provider, rows[i].wire,
                rows[i].endpoint, rows[i].display_name);
      free(rows);
      rc_http = (n < 0) ? 1 : 0;
   }
   else if (strcmp(group, "models") == 0 && strcmp(sub, "org") == 0 && argc >= 4 &&
            (strcmp(argv[3], "add") == 0 || strcmp(argv[3], "set") == 0) && argc >= 7)
   {
      /* models org add|set <model_id> <provider> <wire> [display_name] [endpoint] [--disabled] */
      int enabled = 1;
      for (int i = 4; i < argc; i++)
         if (strcmp(argv[i], "--disabled") == 0)
            enabled = 0;
      const char *display_name = (argc >= 8 && strncmp(argv[7], "--", 2) != 0) ? argv[7] : "";
      const char *endpoint = (argc >= 9 && strncmp(argv[8], "--", 2) != 0) ? argv[8] : "";
      int64_t id = 0;
      if (kb_store_model_catalog_upsert(argv[4], display_name, argv[5], argv[6], endpoint, enabled,
                                        &id) == 0)
      {
         printf("{\"id\":%lld,\"model_id\":\"%s\"}\n", (long long)id, argv[4]);
         rc_http = 0;
      }
      else
         fprintf(stderr, "models org add failed (not authorized or invalid wire)\n");
   }
   else if (strcmp(group, "models") == 0 && strcmp(sub, "org") == 0 && argc >= 5 &&
            strcmp(argv[3], "remove") == 0)
   {
      int64_t removed = 0;
      if (kb_store_model_catalog_remove(argv[4], &removed) == 0)
      {
         printf("{\"model_id\":\"%s\",\"removed\":%lld}\n", argv[4], (long long)removed);
         rc_http = 0;
      }
      else
         fprintf(stderr, "models org remove failed (not authorized)\n");
   }
   else if (strcmp(group, "models") == 0 && strcmp(sub, "org") == 0 && argc >= 6 &&
            strcmp(argv[3], "entitle") == 0)
   {
      int64_t id = 0;
      if (kb_store_model_entitle(argv[4], strtoll(argv[5], NULL, 10), &id) == 0)
      {
         printf("{\"model_id\":\"%s\",\"team\":%s,\"id\":%lld}\n", argv[4], argv[5], (long long)id);
         rc_http = 0;
      }
      else
         fprintf(stderr, "models org entitle failed (not authorized or unknown model/team)\n");
   }
   else if (strcmp(group, "models") == 0 && strcmp(sub, "org") == 0 && argc >= 6 &&
            strcmp(argv[3], "unentitle") == 0)
   {
      int64_t removed = 0;
      if (kb_store_model_unentitle(argv[4], strtoll(argv[5], NULL, 10), &removed) == 0)
      {
         printf("{\"model_id\":\"%s\",\"team\":%s,\"removed\":%lld}\n", argv[4], argv[5],
                (long long)removed);
         rc_http = 0;
      }
      else
         fprintf(stderr, "models org unentitle failed (not authorized)\n");
   }
   else
   {
      fprintf(stderr, "Usage: aimee-kb team create|list|add-member|remove-member ...\n"
                      "       aimee-kb project create|list|attribute ...\n"
                      "       aimee-kb models list\n"
                      "       aimee-kb models org add|set <model_id> <provider> "
                      "<anthropic|openai|responses|gemini> [display_name] [endpoint] [--disabled]\n"
                      "       aimee-kb models org remove <model_id>\n"
                      "       aimee-kb models org entitle|unentitle <model_id> <team_id>\n");
   }

   if (rc_http == 0)
   {
      if (kb_store_tenant_scope_commit() != 0)
      {
         fprintf(stderr, "aimee-kb: commit failed — the change was NOT persisted\n");
         rc_http = 1;
      }
   }
   else
      kb_store_tenant_scope_rollback();
   kb_store_shutdown();
   return rc_http;
}
