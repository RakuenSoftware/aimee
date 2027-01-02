#ifndef CLI_V1_ROUTES_INTERNAL_H
#define CLI_V1_ROUTES_INTERNAL_H
/* INTERNAL: cross-segment decls for the split cli_v1_routes*.c TUs. Private. */
#include "cli_client.h"
#include "aimee_home.h" /* aimee_home() — cross-platform, used outside the _WIN32 guard */
#include "cli_v1_routes.h"
#define V1_MAX_POS   16
#define V1_MAX_FLAGS 32
typedef struct
{
   const char *positional[V1_MAX_POS];
   int pos_count;
   struct
   {
      const char *raw; /* flag name from argv (after --), may include =val */
      const char *value;
   } flags[V1_MAX_FLAGS];
   int flag_count;
} cli_args_t;
/* Consumes marshalled request; returns only a complete typed MCP receipt.
 * Native child credentials only; no alternate/global transport fallback. */
int cli_native_bridge_enabled(void);
char *cli_native_bridge_endpoint(void); /* Owned, explicit loopback only. */
typedef int (*cli_native_finish_fn)(const cli_v1_route_t *, cJSON *, int, int, int, char **);
int cli_native_bridge_forward(cJSON *request, int json_output, int argc, char **argv,
                              cli_native_finish_fn finish);
int cli_v1_args_request_json(int argc, char **argv);
int cli_agent_probe_response_exit_code(cJSON *resp, int argc, char **argv);
int cli_index_investigate_response_is_failure(cJSON *resp);
char *cli_index_worktree_root(const char *method, const cJSON *req);
int cli_index_apply_worktree_project(cJSON *req, const char *root, const cJSON *response);
int cli_ws_output_quiet_bind(int quiet);
/* Start the first upload of an unindexed repository as one detached background
 * job (`aimee index scan <root>`, one per repository on this host) and tell the
 * user. Returns 0 when a job was started or is already running, -1 when none
 * could be started and the caller should upload in the foreground. */
int cli_index_bootstrap_detached(const char *root);
/* Refuse (with a message) an index root inside a hidden directory such as a
 * .aimee/.claude session worktree. Returns 1 when refused. POSIX only. */
int cli_ws_reject_hidden_root(const char *abs_root);
int cli_ws_project_identity(const char *remote, const char *bearer, const char *abs_root, char *out,
                            size_t out_len);
void __attribute__((unused)) cli_v1_sleep_ms(int ms);
const char *cli_v1_run_failure_reason(cJSON *result, cJSON *snapshot);
int git_verify_response_is_failure(cJSON *resp);
int git_cli_response_is_failure(cJSON *resp);
int git_cli_is_help_word(const char *w);
double json_double(cJSON *obj, const char *key, double def);
int json_int(cJSON *obj, const char *key, int def);
const char *json_str(cJSON *obj, const char *key);
cJSON *marshal_model_generate(int argc, char **argv);
cJSON *marshal_audit_fidelity(int argc, char **argv);
cJSON *marshal_audit_provenance(int argc, char **argv);
cJSON *marshal_audit_trace(int argc, char **argv);
cJSON *marshal_config_get(int argc, char **argv);
cJSON *marshal_config_set(int argc, char **argv);
cJSON *marshal_coord_job_start(int argc, char **argv);
cJSON *marshal_coord_jobs_list(int argc, char **argv);
cJSON *marshal_curator_contradictions(int argc, char **argv);
/* The eval.* family lives in cli_v1_routes_f.c. */
cJSON *marshal_eval_candidates(int argc, char **argv);
cJSON *marshal_learning_approaches(int argc, char **argv);
cJSON *marshal_learning_attribution(int argc, char **argv);
cJSON *marshal_learning_resolve(int argc, char **argv);
cJSON *marshal_learning_fate(int argc, char **argv);
cJSON *marshal_eval_candidates_update(int argc, char **argv);
cJSON *marshal_eval_results(int argc, char **argv);
cJSON *marshal_eval_run(int argc, char **argv);
cJSON *marshal_curator_topic(const char *method, int argc, char **argv);
cJSON *marshal_delegate(int argc, char **argv);
cJSON *marshal_delegate_aggregate(int argc, char **argv);
cJSON *marshal_delegate_backend_exec(int argc, char **argv);
cJSON *marshal_delegate_log(int argc, char **argv);
cJSON *marshal_roundtable_review(int argc, char **argv);
cJSON *marshal_delegate_status(int argc, char **argv);
cJSON *marshal_index_blast_radius(int argc, char **argv);
cJSON *marshal_index_ast_grep(int argc, char **argv);
cJSON *marshal_tool_call(int argc, char **argv);
cJSON *marshal_module_command(const char *method, int argc, char **argv);
cJSON *marshal_index_deps(int argc, char **argv);
cJSON *marshal_index_find(int argc, char **argv);
cJSON *marshal_index_find_callers(int argc, char **argv);
cJSON *marshal_index_list(int argc, char **argv);
cJSON *marshal_index_scan(int argc, char **argv);
cJSON *marshal_index_verify(int argc, char **argv);
cJSON *marshal_index_structure(int argc, char **argv);
cJSON *marshal_index_span(int argc, char **argv);
cJSON *marshal_index_investigate(int argc, char **argv);
cJSON *marshal_index_hybrid(int argc, char **argv);
cJSON *marshal_insights_overview(int argc, char **argv);
cJSON *marshal_job_id_request(const char *method, int argc, char **argv);
cJSON *marshal_jobs_list(int argc, char **argv);
cJSON *marshal_kb_build(int argc, char **argv);
cJSON *marshal_kb_docs_push(int argc, char **argv);
cJSON *marshal_kb_pipeline_drain(int argc, char **argv);
cJSON *marshal_kb_ingest(int argc, char **argv);
cJSON *marshal_kb_reembed(int argc, char **argv);

cJSON *marshal_memory_embed(int argc, char **argv);
cJSON *marshal_kb_search(int argc, char **argv);
cJSON *marshal_kb_status(int argc, char **argv);
cJSON *marshal_kb_update(int argc, char **argv);
cJSON *marshal_mcp_recheck(int argc, char **argv);
cJSON *marshal_tool_call(int argc, char **argv);
cJSON *marshal_module_command(const char *method, int argc, char **argv);
cJSON *marshal_agent_args(const char *method, int argc, char **argv);
cJSON *cli_workspace_finalize_root(cJSON *req, int argc, char **argv, const char *root_arg);
cJSON *marshal_workspace_add(int argc, char **argv);
cJSON *marshal_workspace_prepare(int argc, char **argv);
cJSON *marshal_memory_benchmark(int argc, char **argv);
cJSON *marshal_memory_stats(int argc, char **argv);
cJSON *marshal_memory_get(int argc, char **argv);
cJSON *marshal_memory_evidence(int argc, char **argv);
cJSON *marshal_action_receipt(int argc, char **argv);
cJSON *marshal_task_projection(int argc, char **argv);
cJSON *marshal_memory_serve(int argc, char **argv);
cJSON *marshal_memory_claim_card(int argc, char **argv);
cJSON *marshal_memory_delete(int argc, char **argv);
cJSON *marshal_memory_supersede(int argc, char **argv);
cJSON *marshal_memory_list(int argc, char **argv);
cJSON *marshal_memory_read(int argc, char **argv);
cJSON *marshal_memory_health(int argc, char **argv);
cJSON *marshal_aux_test(int argc, char **argv);
cJSON *marshal_learning_application(int argc, char **argv);
cJSON *marshal_learning_task_cost(int argc, char **argv);
cJSON *marshal_memory_receipt(int argc, char **argv);
cJSON *marshal_memory_validity(int argc, char **argv);
cJSON *marshal_memory_hygiene(int argc, char **argv);
cJSON *marshal_memory_recall(int argc, char **argv);
cJSON *marshal_memory_search(int argc, char **argv);
cJSON *marshal_memory_store(int argc, char **argv);
cJSON *marshal_memory_identity(int argc, char **argv);
cJSON *marshal_memory_prefer(int argc, char **argv);
cJSON *marshal_memory_archive(int argc, char **argv);
cJSON *marshal_no_args(const char *method);
cJSON *marshal_notes_search(int argc, char **argv);
cJSON *marshal_primary(int argc, char **argv);
cJSON *marshal_request(const char *method, int argc, char **argv);

/* Whether the last marshal_request that returned NULL already told the user why.
 *
 * A marshalling failure ends the command with no request sent, and for most methods the only
 * evidence was the exit code — see cli_v1_forward. The shared forwarder now prints a generic
 * explanation, but a marshaller that produced a SPECIFIC one must not be doubled up on. So a
 * marshaller that prints calls marshal_request_note_reported(); the forwarder consults this
 * and stays quiet.
 *
 * Reading it CLEARS it, so a stale flag cannot suppress the generic message on a later
 * command in the same process. */
void marshal_request_note_reported(void);
/* The same flag, read without clearing: marshal_request consults it to tell a
 * served spec's own refusal from a spec it could not interpret. */
int marshal_request_peek_reported(void);
int marshal_request_take_reported(void);
cJSON *marshal_rules_delete(int argc, char **argv);
cJSON *marshal_session_attach(int argc, char **argv);
cJSON *marshal_session_brief(int argc, char **argv);
cJSON *marshal_session_close(int argc, char **argv);
cJSON *marshal_session_detach(int argc, char **argv);
cJSON *marshal_session_get(int argc, char **argv);
cJSON *marshal_session_list(int argc, char **argv);
cJSON *marshal_session_presence(int argc, char **argv);
cJSON *marshal_trajectory_batch(int argc, char **argv);
cJSON *marshal_trajectory_export(int argc, char **argv);
cJSON *marshal_wm_get(int argc, char **argv);
cJSON *marshal_wm_list(int argc, char **argv);
cJSON *marshal_wm_set(int argc, char **argv);
cJSON *marshal_worktree_gc(int argc, char **argv);
cJSON *marshal_delegate_sandbox_gc(int argc, char **argv);
void print_aux_config(cJSON *resp);
void print_coord_job_cancel(cJSON *resp);
void print_coord_job_start(cJSON *resp);
void print_coord_job_status(cJSON *resp);
void print_coord_jobs_list(cJSON *resp);
void print_insights_overview(cJSON *resp);
void print_jobs_cancel(cJSON *resp);
void print_jobs_list(cJSON *resp);
void print_jobs_logs(cJSON *resp);
void print_jobs_status(cJSON *resp);
void print_mcp_audit(cJSON *resp);
void print_mcp_content(cJSON *resp);
void print_mcp_recheck(cJSON *resp);
void print_server_health(cJSON *resp);
void print_session_brief(cJSON *resp);
void print_session_get(cJSON *resp);
void print_session_list(cJSON *resp);
void print_toolset_list(cJSON *resp);
void print_toolset_resolve(cJSON *resp);
void print_toolset_show(cJSON *resp);
void pt_print_agent_add(const char *method, cJSON *resp);
void pt_print_agent_disable(const char *method, cJSON *resp);
void pt_print_agent_enable(const char *method, cJSON *resp);
void pt_print_agent_list(const char *method, cJSON *resp);
void pt_print_agent_personas(const char *method, cJSON *resp);
void pt_print_agent_roles(const char *method, cJSON *resp);
void pt_print_agent_local(const char *method, cJSON *resp);
void pt_print_agent_probe(const char *method, cJSON *resp);
void pt_print_agent_remove(const char *method, cJSON *resp);
void pt_print_api_status(const char *method, cJSON *resp);
void pt_print_aux_config_show(const char *method, cJSON *resp);
void pt_print_aux_test(const char *method, cJSON *resp);
void pt_print_config_get(const char *method, cJSON *resp);
void pt_print_config_set(const char *method, cJSON *resp);
void pt_print_config_show(const char *method, cJSON *resp);
void pt_print_cron_add(const char *method, cJSON *resp);
void pt_print_cron_history(const char *method, cJSON *resp);
void pt_print_cron_list(const char *method, cJSON *resp);
void pt_print_cron_run(const char *method, cJSON *resp);
void pt_print_cron_show(const char *method, cJSON *resp);
void pt_print_delegate(const char *method, cJSON *resp);
void pt_print_delegate_launch(const char *method, cJSON *resp);
void pt_print_delegate_log(const char *method, cJSON *resp);
void pt_print_roundtable_review(const char *method, cJSON *resp);
/* 1 when the response carries no review artifact, so the caller's exit status
 * reports "no review happened" rather than success. Defined beside the printer
 * because both answer the same question about the same response. */
int roundtable_review_response_is_failure(cJSON *resp);
void pt_print_delegate_status(const char *method, cJSON *resp);
void pt_print_dogfood_report(const char *method, cJSON *resp);
void pt_print_dogfood_tag(const char *method, cJSON *resp);
void pt_print_eval_candidates(const char *method, cJSON *resp);
void pt_print_learning_approaches(const char *method, cJSON *resp);
void pt_print_learning_attribution(const char *method, cJSON *resp);
void pt_print_learning_resolve(const char *method, cJSON *resp);
void pt_print_learning_fate(const char *method, cJSON *resp);
void pt_print_eval_candidates_update(const char *method, cJSON *resp);
void pt_print_eval_results(const char *method, cJSON *resp);
void pt_print_eval_run(const char *method, cJSON *resp);
void pt_print_get_help(const char *method, cJSON *resp);
void pt_print_git_verify(const char *method, cJSON *resp);
void pt_print_graph_sync_code(const char *method, cJSON *resp);
void pt_print_hud_status(const char *method, cJSON *resp);
void pt_print_identity_diff(const char *method, cJSON *resp);
void pt_print_identity_show(const char *method, cJSON *resp);
void pt_print_identity_snapshot(const char *method, cJSON *resp);
void pt_print_index_blast_radius(const char *method, cJSON *resp);
void pt_print_index_deps(const char *method, cJSON *resp);
void pt_print_index_find(const char *method, cJSON *resp);
void pt_print_index_find_callers(const char *method, cJSON *resp);
void pt_print_index_list(const char *method, cJSON *resp);
void pt_print_index_scan(const char *method, cJSON *resp);
void pt_print_index_verify(const char *method, cJSON *resp);
void pt_print_index_structure(const char *method, cJSON *resp);
void pt_print_index_span(const char *method, cJSON *resp);
void pt_print_index_investigate(const char *method, cJSON *resp);
void pt_print_index_hybrid(const char *method, cJSON *resp);
void pt_print_init_run(const char *method, cJSON *resp);
void pt_print_insights_overview(const char *method, cJSON *resp);
void pt_print_job_cancel(const char *method, cJSON *resp);
void pt_print_job_list(const char *method, cJSON *resp);
void pt_print_job_start(const char *method, cJSON *resp);
void pt_print_job_status(const char *method, cJSON *resp);
void pt_print_jobs_cancel(const char *method, cJSON *resp);
void pt_print_jobs_list(const char *method, cJSON *resp);
void pt_print_jobs_logs(const char *method, cJSON *resp);
void pt_print_jobs_status(const char *method, cJSON *resp);
void pt_print_kb_build(const char *method, cJSON *resp);
void pt_print_kb_docs_push(const char *method, cJSON *resp);
void pt_print_kb_pipeline(const char *method, cJSON *resp);
void pt_print_kb_ingest(const char *method, cJSON *resp);
void pt_print_kb_ingest_status(const char *method, cJSON *resp);
void pt_print_kb_search(const char *method, cJSON *resp);
void pt_print_kb_status(const char *method, cJSON *resp);
void pt_print_mcp_audit(const char *method, cJSON *resp);
void pt_print_mcp_recheck(const char *method, cJSON *resp);
void pt_print_memory_get(const char *method, cJSON *resp);
void pt_print_memory_list(const char *method, cJSON *resp);
void pt_print_memory_read(const char *method, cJSON *resp);
void pt_print_memory_search(const char *method, cJSON *resp);
void pt_print_memory_health(const char *method, cJSON *resp);
void pt_print_memory_stats(const char *method, cJSON *resp);
void pt_print_memory_store(const char *method, cJSON *resp);
void pt_print_model_list(const char *method, cJSON *resp);
void pt_print_model_refresh(const char *method, cJSON *resp);
void pt_print_model_show(const char *method, cJSON *resp);
void pt_print_primary_set(const char *method, cJSON *resp);
void pt_print_provider_get(const char *method, cJSON *resp);
void pt_print_provider_list(const char *method, cJSON *resp);
void pt_print_provider_models(const char *method, cJSON *resp);
void pt_print_provider_quota(const char *method, cJSON *resp);
void pt_print_provider_set(const char *method, cJSON *resp);
void pt_print_provider_show(const char *method, cJSON *resp);
void pt_print_provider_test(const char *method, cJSON *resp);
void pt_print_rules_delete(const char *method, cJSON *resp);
void pt_print_rules_generate(const char *method, cJSON *resp);
void pt_print_server_health(const char *method, cJSON *resp);
void pt_print_session_attach(const char *method, cJSON *resp);
void pt_print_session_brief(const char *method, cJSON *resp);
void pt_print_session_close(const char *method, cJSON *resp);
void pt_print_session_detach(const char *method, cJSON *resp);
void pt_print_session_get(const char *method, cJSON *resp);
void pt_print_session_list(const char *method, cJSON *resp);
void pt_print_session_presence(const char *method, cJSON *resp);
void pt_print_skill_group(const char *method, cJSON *resp);
void pt_print_skill_list(const char *method, cJSON *resp);
void pt_print_grant_set(const char *method, cJSON *resp);
void pt_print_grant_revoke(const char *method, cJSON *resp);
void pt_print_grant_list(const char *method, cJSON *resp);
void pt_print_skill_show(const char *method, cJSON *resp);
void pt_print_toolset_list(const char *method, cJSON *resp);
void pt_print_toolset_resolve(const char *method, cJSON *resp);
void pt_print_toolset_show(const char *method, cJSON *resp);
void pt_print_trajectory_batch(const char *method, cJSON *resp);
void pt_print_trajectory_export(const char *method, cJSON *resp);
void pt_print_trigger_cancel(const char *method, cJSON *resp);
void pt_print_trigger_fire(const char *method, cJSON *resp);
void pt_print_trigger_list(const char *method, cJSON *resp);
void pt_print_trigger_status(const char *method, cJSON *resp);
void pt_print_wm_get(const char *method, cJSON *resp);
void pt_print_wm_list(const char *method, cJSON *resp);
void pt_print_wm_set(const char *method, cJSON *resp);
void pt_print_workers(const char *method, cJSON *resp);
void pt_print_audit(const char *method, cJSON *resp);
void pt_print_workspace_add(const char *method, cJSON *resp);
void pt_print_workspace_get(const char *method, cJSON *resp);
void pt_print_workspace_list(const char *method, cJSON *resp);
void pt_print_workspace_mirror_sync(const char *method, cJSON *resp);
void pt_print_workspace_remove(const char *method, cJSON *resp);
void pt_print_worktree_gc(const char *method, cJSON *resp);
const char *cli_args_get(const cli_args_t *opts, const char *name);
int cli_args_get_int(const cli_args_t *opts, const char *name, int def);
int cli_args_has_flag(const cli_args_t *opts, const char *name);
void cli_args_parse(int argc, char **argv, const char **bool_flags, cli_args_t *out);

/* The largest /v1 request body the server will accept, mirrored client-side so
 * the CLI can refuse an oversized request itself. A body over this is dropped by
 * the listener before it is parsed, which the client can otherwise only report as
 * "could not reach the endpoint" — blaming a server that is up and answering.
 *
 * Mirrored rather than included because headers/server.h pulls in the server's
 * own dependency chain, which the CLI does not build against.
 * test_cli_v1_body_cap_matches_server pins these equal to SHTTP_MAX_BODY /
 * SHTTP_MAX_ROUNDTABLE_BODY. */
#define CLI_V1_MAX_BODY (4 * 1024 * 1024)

/* Keep in step with ROUNDTABLE_MAX_ARTIFACT / SHTTP_MAX_ROUNDTABLE_BODY in
 * headers/server.h (2x the artifact); test_cli_v1_body_cap_matches_server pins
 * them equal. CLI_V1_MAX_ROUNDTABLE_ARTIFACT is what the three artifact reads in
 * marshal_roundtable_review pass to marshal_read_*_limited -- it was written out
 * as a bare 16MB literal at each of them. */
#define CLI_V1_MAX_ROUNDTABLE_ARTIFACT (8 * 1024 * 1024)
#define CLI_V1_MAX_ROUNDTABLE_BODY     (2 * CLI_V1_MAX_ROUNDTABLE_ARTIFACT)
#define CLI_V1_MAX_RE_BODY             (16 * 1024 * 1024)

void cli_v1_manifest_cache_store(const char *endpoint, const cJSON *doc);
cJSON *cli_v1_manifest_cache_load(const char *endpoint, int max_age_secs);

/* Domain printers split from cli_v1_routes_c.c into cli_v1_print_domain.c */
void print_worktree_gc(cJSON *resp);
void print_session_close(cJSON *resp);
void print_rules_delete(cJSON *resp);
void print_agent_list(cJSON *resp);
void print_agent_local(cJSON *resp);
void print_agent_add(cJSON *resp);
void print_agent_remove(cJSON *resp);
void print_agent_enabled(cJSON *resp, int enabled);
void print_agent_string_list(cJSON *resp, const char *key, const char *label);
void print_agent_probe(cJSON *resp);
void print_trigger_list(cJSON *resp);
void print_trigger_status(cJSON *resp);
void print_trigger_fire(cJSON *resp);
void print_trigger_cancel(cJSON *resp);
void print_cron_list(cJSON *resp);
void print_cron_show(cJSON *resp);
void print_cron_history(cJSON *resp);
void print_cron_run(cJSON *resp);
void print_index_scan(cJSON *resp);
void print_index_verify(cJSON *resp);
void print_index_list(cJSON *resp);
void print_index_find(cJSON *resp);
void print_index_blast_radius(cJSON *resp);
void print_index_structure(cJSON *resp);
void print_index_callers(cJSON *resp);
void print_index_deps(cJSON *resp);
void print_hud_status(cJSON *resp);
void print_init_run(cJSON *resp);
void print_episode_list(cJSON *resp);
void print_delegate_status_object(cJSON *job, cJSON *full_result, cJSON *result_limit);
void print_workspace_add(cJSON *resp);
void print_workspace_get(cJSON *resp);
void print_workspace_list(cJSON *resp);

/* Workspace push & mirror-sync split from cli_v1_routes_d.c into cli_v1_workspace_push.c */
cJSON *cli_v1_send(const char *remote, const char *bearer, const char *verb, const char *path,
                   const char *body, int timeout_ms, int *status_out);
cJSON *cli_v1_run_and_poll(const char *remote, const char *bearer, const char *verb,
                           const char *path, const char *body, int timeout_ms);
int cli_ws_ingest_tree(const char *remote, const char *bearer, const char *abs_root);
int cli_v1_mirror_sync_chunked(cJSON *req, int timeout, int json_output);

#endif
