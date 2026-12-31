/* kb_http_code_graph.c: code graph query HTTP handlers (hubs, graph, surprising).
 *
 * Split out of kb_http_code.c along the same seam as kb_http_code_graphfb.c,
 * kb_http_code_lifecycle.c, and kb_http_code_context.c.
 */
#include "kb_http_code.h"
#include "aimee.h"
#include "cJSON.h"
#include "modules/kb/c/canonical_index.h"
#include "modules/kb/c/code_projection.h"
#include "modules/kb/c/kb_runtime_state.h"
#include "modules/kb/c/lifecycle.h"
#include "modules/kb/c/pgvec_transport.h"
#include "kb/kb_graph_analytics.h"
#include "kb/kb_service_graph.h"
#include "kb/kb_surprising_judge.h"
#include "kb/prompt_sanitizer.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* GET /v1/code/graph/hubs?project=<proj>&max_results=N
 *
 * Graph analytics (proposal §4): rank a project's most-connected symbols by
 * degree centrality over the visible code projection graph — a refactor-risk
 * signal ("editing this touches a lot"). Reads the published generation's edges
 * (kb_store_code_projection_list_edges), computes hubs with the pure kb_graph_hubs,
 * and returns the top N with in/out/weighted degree. Read-only. */
#define HUBS_MAX_EDGES 10000

int handle_get_code_graph_hubs(const char *query_string, char *out_buf, int out_cap)
{
   char project[256] = "";
   int scope_status =
       code_request_project(query_string, project, sizeof(project), 0, NULL, out_buf, out_cap);
   if (scope_status)
      return scope_status;

   int max_r = 20;
   char mr[16] = "";
   if (code_qparam(query_string, "max_results", mr, sizeof(mr)))
      max_r = atoi(mr);
   if (max_r < 1)
      max_r = 1;
   if (max_r > 200)
      max_r = 200;

   if (!kb_store_is_initialized())
   {
      snprintf(out_buf, (size_t)out_cap, "{\"error\":\"knowledge service not initialized\"}");
      return 503;
   }

   code_projection_edge_t *edges = calloc(HUBS_MAX_EDGES, sizeof(*edges));
   kb_graph_edge_t *gedges = calloc(HUBS_MAX_EDGES, sizeof(*gedges));
   kb_graph_hub_t *hubs = calloc((size_t)max_r, sizeof(*hubs));
   if (!edges || !gedges || !hubs)
   {
      free(edges);
      free(gedges);
      free(hubs);
      snprintf(out_buf, (size_t)out_cap, "{\"error\":\"oom\"}");
      return 500;
   }

   int ne = kb_store_code_projection_list_edges(project, edges, HUBS_MAX_EDGES);
   if (ne < 0)
   {
      free(edges);
      free(gedges);
      free(hubs);
      snprintf(out_buf, (size_t)out_cap,
               "{\"error\":\"projection graph unavailable (knowledge service not initialized)\"}");
      return 503;
   }
   for (int i = 0; i < ne; i++)
   {
      snprintf(gedges[i].source, sizeof(gedges[i].source), "%s", edges[i].source);
      snprintf(gedges[i].target, sizeof(gedges[i].target), "%s", edges[i].target);
      gedges[i].weight = edges[i].structural_weight;
   }
   free(edges); /* converted; drop before kb_graph_hubs allocates its accumulator */
   edges = NULL;

   int nh = kb_graph_hubs(gedges, ne, hubs, max_r);
   if (nh < 0)
      nh = 0;

   cJSON *resp = cJSON_CreateObject();
   if (!resp)
   {
      free(gedges);
      free(hubs);
      snprintf(out_buf, (size_t)out_cap, "{\"error\":\"oom\"}");
      return 500;
   }
   cJSON_AddStringToObject(resp, "status", "ok");
   cJSON_AddStringToObject(resp, "project", project);
   cJSON_AddNumberToObject(resp, "edge_count", ne);
   /* A full edge buffer means the projection graph was larger than the analytics
    * cap, so the degree counts are over a (deterministic, source/target-ordered)
    * prefix rather than the whole graph — surface that instead of implying totals. */
   cJSON_AddBoolToObject(resp, "truncated", ne >= HUBS_MAX_EDGES);
   cJSON *arr = cJSON_AddArrayToObject(resp, "hubs");
   for (int i = 0; arr && i < nh; i++)
   {
      cJSON *h = cJSON_CreateObject();
      if (!h)
         continue;
      cJSON_AddStringToObject(h, "node", hubs[i].node);
      cJSON_AddNumberToObject(h, "degree", hubs[i].degree);
      cJSON_AddNumberToObject(h, "in_degree", hubs[i].in_degree);
      cJSON_AddNumberToObject(h, "out_degree", hubs[i].out_degree);
      cJSON_AddNumberToObject(h, "weighted_degree", hubs[i].weighted_degree);
      cJSON_AddItemToArray(arr, h);
   }

   char *s = cJSON_PrintUnformatted(resp);
   int status = 200;
   if (!s)
   {
      snprintf(out_buf, (size_t)out_cap, "{\"error\":\"oom\"}");
      status = 500;
   }
   else if (strlen(s) >= (size_t)out_cap)
   {
      snprintf(
          out_buf, (size_t)out_cap,
          "{\"error\":\"result too large; reduce max_results\",\"code\":\"result_too_large\"}");
      status = 413;
   }
   else
   {
      snprintf(out_buf, (size_t)out_cap, "%s", s);
   }
   free(s);
   cJSON_Delete(resp);
   free(gedges);
   free(hubs);
   return status;
}

/* GET /v1/code/graph?project=<proj>&node=<node>&max_results=N
 * Read-only node-neighborhood projection (proposal §8): the incident projection
 * edges of `node` — its callers/callees/containers/etc — each with the relation,
 * direction (out = node→neighbor, in = neighbor→node, self = recursive edge),
 * structural-trust weight, and the §3 provenance tag. Backs the webchat graph
 * view; not on the agent hot path. Reuses kb_store_code_projection_list_edges (the
 * published generation's edges, capped at HUBS_MAX_EDGES) and
 * kb_graph_edge_provenance. Emits `neighbor_count` (rows returned), `match_count`
 * (total incident, pre-cap), and `truncated` (page cap hit OR scan window full). */
int handle_get_code_graph(const char *query_string, char *out_buf, int out_cap)
{
   char project[256] = "";
   char node[512] = "";
   int scope_status =
       code_request_project(query_string, project, sizeof(project), 0, NULL, out_buf, out_cap);
   if (scope_status)
      return scope_status;
   if (!code_qparam(query_string, "node", node, sizeof(node)) || !node[0])
      return code_scan_write_error(out_buf, out_cap, "missing node");

   int max_r = 50;
   char mr[16] = "";
   if (code_qparam(query_string, "max_results", mr, sizeof(mr)))
      max_r = atoi(mr);
   if (max_r < 1)
      max_r = 1;
   if (max_r > 200)
      max_r = 200;

   if (!kb_store_is_initialized())
   {
      snprintf(out_buf, (size_t)out_cap, "{\"error\":\"knowledge service not initialized\"}");
      return 503;
   }

   code_projection_edge_t *edges = calloc(HUBS_MAX_EDGES, sizeof(*edges));
   if (!edges)
   {
      snprintf(out_buf, (size_t)out_cap, "{\"error\":\"oom\"}");
      return 500;
   }

   int ne = kb_store_code_projection_list_edges(project, edges, HUBS_MAX_EDGES);
   if (ne < 0)
   {
      free(edges);
      snprintf(out_buf, (size_t)out_cap,
               "{\"error\":\"projection graph unavailable (knowledge service not initialized)\"}");
      return 503;
   }

   cJSON *resp = cJSON_CreateObject();
   if (!resp)
   {
      free(edges);
      snprintf(out_buf, (size_t)out_cap, "{\"error\":\"oom\"}");
      return 500;
   }
   cJSON_AddStringToObject(resp, "status", "ok");
   cJSON_AddStringToObject(resp, "project", project);
   cJSON_AddStringToObject(resp, "node", node);
   cJSON *arr = cJSON_AddArrayToObject(resp, "neighbors");
   int emitted = 0; /* edges actually written to the array (after the max_r cap) */
   int matched = 0; /* edges incident to `node`, counted before the cap */
   /* Scan the whole edge window so `matched` reflects the node's true incident
    * count even once `emitted` has hit max_r; that lets `truncated` distinguish a
    * page cap from a complete neighborhood. */
   for (int i = 0; i < ne; i++)
   {
      const char *dir = NULL, *neighbor = NULL;
      int is_source = edges[i].source[0] && strcmp(edges[i].source, node) == 0;
      int is_target = edges[i].target[0] && strcmp(edges[i].target, node) == 0;
      if (is_source && is_target)
      {
         dir = "self"; /* recursive / self-referential edge (e.g. a self-call) */
         neighbor = node;
      }
      else if (is_source)
      {
         dir = "out"; /* node --relation--> neighbor */
         neighbor = edges[i].target;
      }
      else if (is_target)
      {
         dir = "in"; /* neighbor --relation--> node (e.g. callers) */
         neighbor = edges[i].source;
      }
      if (!dir || !neighbor || !neighbor[0])
         continue;
      matched++;
      if (!arr || emitted >= max_r)
         continue; /* counted toward `matched`/truncation, but past the page cap */
      cJSON *n = cJSON_CreateObject();
      if (!n)
         continue;
      cJSON_AddStringToObject(n, "neighbor", neighbor);
      cJSON_AddStringToObject(n, "relation", edges[i].relation);
      cJSON_AddStringToObject(n, "direction", dir);
      cJSON_AddNumberToObject(n, "structural_weight", edges[i].structural_weight);
      cJSON_AddStringToObject(
          n, "provenance", kb_graph_edge_provenance("code_projection", edges[i].structural_weight));
      cJSON_AddItemToArray(arr, n);
      emitted++;
   }
   cJSON_AddNumberToObject(resp, "neighbor_count", emitted);
   cJSON_AddNumberToObject(resp, "match_count", matched);
   /* Two independent truncation sources: the per-request page cap (matched > emitted)
    * and the projection scan window — a full edge buffer (ne >= HUBS_MAX_EDGES) means
    * the scan covered only a deterministic prefix, so even `matched` may undercount. */
   cJSON_AddBoolToObject(resp, "truncated", matched > emitted || ne >= HUBS_MAX_EDGES);
   free(edges);

   char *s = cJSON_PrintUnformatted(resp);
   int status = 200;
   if (!s)
   {
      snprintf(out_buf, (size_t)out_cap, "{\"error\":\"oom\"}");
      status = 500;
   }
   else if (strlen(s) >= (size_t)out_cap)
   {
      snprintf(
          out_buf, (size_t)out_cap,
          "{\"error\":\"result too large; reduce max_results\",\"code\":\"result_too_large\"}");
      status = 413;
   }
   else
   {
      snprintf(out_buf, (size_t)out_cap, "%s", s);
   }
   free(s);
   cJSON_Delete(resp);
   return status;
}

int handle_get_code_graph_route(const char *method, const char *query_string, char *out_buf,
                                int out_cap)
{
   if (strcmp(method, "GET") != 0)
      return code_method_not_allowed(out_buf, out_cap);
   return handle_get_code_graph(query_string, out_buf, out_cap);
}

/* GET /v1/code/graph/surprising?project&max_results&k&d_min&percentile&min_cosine
 * §4 surprising links: file-node pairs that are semantically CLOSE (high embedding
 * cosine) yet structurally FAR (graph hop-distance >= d_min, or disconnected) — the
 * "this module reinvented that one" signal. Gathers candidate high-similarity pairs
 * from code_embeddings (pgvec self-kNN; a row's node_key === the projection file-node
 * key, so pairs join the graph directly), then filters them against the projection
 * graph with the pure `kb_graph_surprising` (data-driven cosine percentile + hop
 * distance). Read-only analytics, off the agent hot path. With `judge=true` the top
 * candidates additionally go through the §4 relevance gate — a shared-symbol
 * cross-check plus ONE batched Tier-B LLM-judge call (kb_surprising_judge) that
 * confirms genuine parallel/duplicated logic vs coincidental similarity; without a
 * configured LLM that degrades to unconfirmed structural candidates. */
#define SURPRISING_MAX_PAIRS 1000
/* Bound on anchor rows the self-kNN probes, so cost is O(anchors*k) HNSW probes
 * regardless of project size; a huge project is sampled (and flagged truncated). */
#define SURPRISING_MAX_ANCHORS 5000
/* Cap on links sent to the LLM judge in one batch (bounds the prompt + latency). */
#define SURPRISING_JUDGE_MAX 12
/* §4 precision self-suppress: don't act on the judge-sampled precision until this many
 * candidates have been judged; halve the rolling (judged,confirmed) counters once they
 * exceed the cap so the metric tracks RECENT precision, not all-time. */
#define SURPRISING_PRECISION_MIN_SAMPLES 20
#define SURPRISING_PRECISION_DECAY_CAP   500

/* Read the rolling per-project judge stats (count judged + count confirmed) used to
 * sample the structural generator's precision. Absent keys -> 0. */
static void surprising_stats_get(const char *project, int *judged, int *confirmed)
{
   char key[320], val[64];
   *judged = 0;
   *confirmed = 0;
   snprintf(key, sizeof(key), "surprising_judged:%s", project);
   if (kb_store_kb_runtime_state_get(key, val, sizeof(val)) == 0)
      *judged = atoi(val);
   snprintf(key, sizeof(key), "surprising_confirmed:%s", project);
   if (kb_store_kb_runtime_state_get(key, val, sizeof(val)) == 0)
      *confirmed = atoi(val);
}

/* Accumulate this request's (judged, confirmed) into the rolling stats, decaying when
 * the sample grows past the cap so older precision fades. Best-effort. */
static void surprising_stats_add(const char *project, int dj, int dc)
{
   if (dj <= 0)
      return;
   int judged = 0, confirmed = 0;
   surprising_stats_get(project, &judged, &confirmed);
   judged += dj;
   confirmed += dc;
   if (judged > SURPRISING_PRECISION_DECAY_CAP)
   {
      judged /= 2;
      confirmed /= 2;
   }
   char key[320], val[32];
   snprintf(key, sizeof(key), "surprising_judged:%s", project);
   snprintf(val, sizeof(val), "%d", judged);
   kb_store_kb_runtime_state_set(key, val);
   snprintf(key, sizeof(key), "surprising_confirmed:%s", project);
   snprintf(val, sizeof(val), "%d", confirmed);
   kb_store_kb_runtime_state_set(key, val);
}

int handle_get_code_graph_surprising(const char *query_string, char *out_buf, int out_cap)
{
   char project[256] = "";
   int scope_status =
       code_request_project(query_string, project, sizeof(project), 0, NULL, out_buf, out_cap);
   if (scope_status)
      return scope_status;

   char tmp[32] = "";
   int max_r = 20;
   if (code_qparam(query_string, "max_results", tmp, sizeof(tmp)))
      max_r = atoi(tmp);
   if (max_r < 1)
      max_r = 1;
   if (max_r > 200)
      max_r = 200;

   int k = 5; /* nearest neighbors gathered per file node */
   if (code_qparam(query_string, "k", tmp, sizeof(tmp)))
      k = atoi(tmp);
   if (k < 1)
      k = 1;
   if (k > 50)
      k = 50;

   int d_min = 4; /* min structural hop distance to count as "far" */
   if (code_qparam(query_string, "d_min", tmp, sizeof(tmp)))
      d_min = atoi(tmp);
   if (d_min < 1)
      d_min = 1;

   double percentile = 0.9; /* data-driven cosine floor: top decile of candidates */
   if (code_qparam(query_string, "percentile", tmp, sizeof(tmp)))
      percentile = atof(tmp);
   if (percentile < 0.0)
      percentile = 0.0;
   if (percentile > 1.0)
      percentile = 1.0;

   double min_cosine = 0.5; /* prefilter floor on the SQL gather (relevance gate) */
   if (code_qparam(query_string, "min_cosine", tmp, sizeof(tmp)))
      min_cosine = atof(tmp);
   if (min_cosine < 0.0)
      min_cosine = 0.0;
   if (min_cosine > 1.0)
      min_cosine = 1.0;

   int judge = 0; /* opt-in LLM confirmation of the top candidates */
   if (code_qparam(query_string, "judge", tmp, sizeof(tmp)))
      judge = (strcmp(tmp, "true") == 0 || strcmp(tmp, "1") == 0);

   if (!kb_store_is_initialized())
   {
      snprintf(out_buf, (size_t)out_cap, "{\"error\":\"knowledge service not initialized\"}");
      return 503;
   }

   code_projection_edge_t *edges = calloc(HUBS_MAX_EDGES, sizeof(*edges));
   kb_graph_edge_t *gedges = calloc(HUBS_MAX_EDGES, sizeof(*gedges));
   char *a_keys = calloc(SURPRISING_MAX_PAIRS, KB_GRAPH_NODE_MAX);
   char *b_keys = calloc(SURPRISING_MAX_PAIRS, KB_GRAPH_NODE_MAX);
   double *cosines = calloc(SURPRISING_MAX_PAIRS, sizeof(*cosines));
   kb_graph_pair_t *pairs = calloc(SURPRISING_MAX_PAIRS, sizeof(*pairs));
   /* One extra slot: ask kb_graph_surprising for max_r+1 so a return of >max_r
    * tells us the result was page-capped (we still emit only max_r) — precise
    * truncation, vs. over-reporting whenever exactly max_r qualify. */
   kb_graph_surprising_t *out = calloc((size_t)max_r + 1, sizeof(*out));
   if (!edges || !gedges || !a_keys || !b_keys || !cosines || !pairs || !out)
   {
      free(edges);
      free(gedges);
      free(a_keys);
      free(b_keys);
      free(cosines);
      free(pairs);
      free(out);
      snprintf(out_buf, (size_t)out_cap, "{\"error\":\"oom\"}");
      return 500;
   }

   int ne = kb_store_code_projection_list_edges(project, edges, HUBS_MAX_EDGES);
   if (ne < 0)
   {
      free(edges);
      free(gedges);
      free(a_keys);
      free(b_keys);
      free(cosines);
      free(pairs);
      free(out);
      snprintf(out_buf, (size_t)out_cap,
               "{\"error\":\"projection graph unavailable (knowledge service not initialized)\"}");
      return 503;
   }
   /* Build the distance graph WITHOUT the project containment super-hub. The
    * projection has a `project --contains--> <every file>` edge, so over the full
    * graph any two same-project files are exactly 2 hops apart (file ← project →
    * file) — the hop-distance signal would be meaningless. Dropping project-incident
    * edges makes distance reflect real code coupling (file → symbol → … → file), so
    * a semantically-close pair that is structurally far/disconnected actually shows. */
   int ng = 0;
   for (int i = 0; i < ne; i++)
   {
      if (strncmp(edges[i].source, "project:", 8) == 0 ||
          strncmp(edges[i].target, "project:", 8) == 0)
         continue;
      snprintf(gedges[ng].source, sizeof(gedges[ng].source), "%s", edges[i].source);
      snprintf(gedges[ng].target, sizeof(gedges[ng].target), "%s", edges[i].target);
      gedges[ng].weight = edges[i].structural_weight;
      ng++;
   }
   free(edges);
   edges = NULL;

   /* np == 0 is a legitimate empty (project not embedded yet, or no candidate
    * pairs); np < 0 is a genuine vector-store failure (no connection / query error)
    * and must NOT masquerade as "no surprising links" — surface it as a 503 so
    * callers/alerting can tell an outage from an empty result. */
   int np = pgvec_code_similar_pairs(project, k, min_cosine, SURPRISING_MAX_ANCHORS, a_keys, b_keys,
                                     KB_GRAPH_NODE_MAX, cosines, SURPRISING_MAX_PAIRS);
   if (np < 0)
   {
      free(gedges);
      free(a_keys);
      free(b_keys);
      free(cosines);
      free(pairs);
      free(out);
      snprintf(out_buf, (size_t)out_cap, "{\"error\":\"vector store unavailable\"}");
      return 503;
   }
   for (int i = 0; i < np; i++)
   {
      snprintf(pairs[i].a, sizeof(pairs[i].a), "%s", a_keys + (size_t)i * KB_GRAPH_NODE_MAX);
      snprintf(pairs[i].b, sizeof(pairs[i].b), "%s", b_keys + (size_t)i * KB_GRAPH_NODE_MAX);
      pairs[i].cosine = cosines[i];
   }
   free(a_keys);
   free(b_keys);
   free(cosines);
   a_keys = b_keys = NULL;
   cosines = NULL;

   int ns = kb_graph_surprising(gedges, ng, pairs, np, percentile, d_min, out, max_r + 1);
   if (ns < 0)
      ns = 0;
   int links_truncated = ns > max_r; /* the +1 probe overflowed -> more qualify */
   if (ns > max_r)
      ns = max_r;
   free(gedges);
   free(pairs);
   gedges = NULL;
   pairs = NULL;

   /* §4 precision self-suppress + rolling judge stats. The LLM judge samples the
    * structural generator's precision (confirmed/judged); when NOT judging, suppress
    * the unjudged candidates if that sampled precision has fallen below the configured
    * floor — they'd be mostly false positives. Floor <= 0 (default) disables it. */
   int have_cfg = config_present();
   double precision_floor = have_cfg ? config_code_surprising_precision_floor() : 0.0;
   int stat_judged = 0, stat_confirmed = 0;
   surprising_stats_get(project, &stat_judged, &stat_confirmed);
   int suppressed = 0;
   if (!judge &&
       kb_surprising_precision_suppress(stat_judged, stat_confirmed,
                                        SURPRISING_PRECISION_MIN_SAMPLES, precision_floor))
   {
      suppressed = 1;
      ns = 0; /* historically low-precision structural candidates -> show none */
      links_truncated = 0;
   }

   /* §4 relevance gate (opt-in): confirm the top links with one batched LLM judge.
    * Bounded to SURPRISING_JUDGE_MAX (prompt/latency). Degrades to unconfirmed if no
    * Tier-B LLM is configured (judged stays 0). The verdicts also feed the precision
    * sample above for future requests. */
   kb_surprising_verdict_t *verdicts = NULL;
   int jn = 0, judged_n = 0, confirmed_n = 0;
   if (judge && ns > 0 && have_cfg)
   {
      jn = ns < SURPRISING_JUDGE_MAX ? ns : SURPRISING_JUDGE_MAX;
      verdicts = calloc((size_t)jn, sizeof(*verdicts));
      if (verdicts)
      {
         char jerr[256] = "";
         /* Copied out: the command reaches the judge, which runs a sidecar or a
          * provider round trip. */
         char judge_cmd[CONFIG_COPY_MAX];
         config_kb_curator_judge_command_copy(judge_cmd, sizeof(judge_cmd));
         int r = kb_surprising_judge(judge_cmd, project, out, jn, verdicts, jerr, sizeof(jerr));
         if (r > 0)
         {
            judged_n = r;
            for (int i = 0; i < jn; i++)
               if (verdicts[i].judged && verdicts[i].confirmed)
                  confirmed_n++;
            surprising_stats_add(project, judged_n, confirmed_n);
         }
      }
   }

   cJSON *resp = cJSON_CreateObject();
   if (!resp)
   {
      free(verdicts);
      free(out);
      snprintf(out_buf, (size_t)out_cap, "{\"error\":\"oom\"}");
      return 500;
   }
   cJSON_AddStringToObject(resp, "status", "ok");
   cJSON_AddStringToObject(resp, "project", project);
   cJSON_AddNumberToObject(resp, "candidate_count", np);
   /* edge_count is the COUPLING-graph size (project-hub edges excluded), i.e. the
    * graph hop distance was actually computed over. */
   cJSON_AddNumberToObject(resp, "edge_count", ng);
   cJSON_AddNumberToObject(resp, "d_min", d_min);
   cJSON_AddNumberToObject(resp, "percentile", percentile);
   cJSON *arr = cJSON_AddArrayToObject(resp, "links");
   for (int i = 0; arr && i < ns; i++)
   {
      cJSON *l = cJSON_CreateObject();
      if (!l)
         continue;
      cJSON_AddStringToObject(l, "a", out[i].a);
      cJSON_AddStringToObject(l, "b", out[i].b);
      cJSON_AddNumberToObject(l, "cosine", out[i].cosine);
      /* Stable schema: every link carries BOTH fields. `hops` is the undirected
       * shortest-path distance (-1 = unreachable within the BFS bound), and
       * `disconnected` is the convenience boolean for that case — structurally
       * unrelated yet semantically close is the strongest surprising signal. */
      cJSON_AddNumberToObject(l, "hops", out[i].hops);
      cJSON_AddBoolToObject(l, "disconnected", out[i].hops < 0);
      /* §4 confirmation: shared_symbols only when the pair was actually sent (else 0
       * would conflate "computed none" with "not computed"); confirmed + reason only
       * when the LLM returned a verdict. */
      if (verdicts && i < jn && verdicts[i].sent)
      {
         cJSON_AddNumberToObject(l, "shared_symbols", verdicts[i].shared_symbols);
         if (verdicts[i].judged)
         {
            cJSON_AddBoolToObject(l, "confirmed", verdicts[i].confirmed);
            if (verdicts[i].reason[0])
               cJSON_AddStringToObject(l, "reason", verdicts[i].reason);
         }
      }
      cJSON_AddItemToArray(arr, l);
   }
   free(verdicts);
   cJSON_AddNumberToObject(resp, "link_count", ns);
   /* How many links the LLM judge actually confirmed/rejected (0 = judging off or no
    * Tier-B LLM configured -> links are unconfirmed structural candidates). */
   if (judge)
      cJSON_AddNumberToObject(resp, "judged", judged_n);
   /* §4 self-suppress observability: the judge-sampled structural precision and its
    * sample size; `suppressed` true when an unjudged request returned nothing because
    * that precision is below the floor. */
   if (stat_judged > 0)
      cJSON_AddNumberToObject(resp, "sampled_precision",
                              (double)stat_confirmed / (double)stat_judged);
   cJSON_AddNumberToObject(resp, "judged_samples", stat_judged);
   if (suppressed)
      cJSON_AddBoolToObject(resp, "suppressed", 1);
   /* Truncated if the page cap bound the links (precise: the +1 probe overflowed),
    * or either input scan filled its window (edges or candidate pairs) so the
    * candidate set was itself a prefix. */
   cJSON_AddBoolToObject(resp, "truncated",
                         links_truncated || ne >= HUBS_MAX_EDGES || np >= SURPRISING_MAX_PAIRS);
   free(out);

   char *s = cJSON_PrintUnformatted(resp);
   int status = 200;
   if (!s)
   {
      snprintf(out_buf, (size_t)out_cap, "{\"error\":\"oom\"}");
      status = 500;
   }
   else if (strlen(s) >= (size_t)out_cap)
   {
      snprintf(
          out_buf, (size_t)out_cap,
          "{\"error\":\"result too large; reduce max_results\",\"code\":\"result_too_large\"}");
      status = 413;
   }
   else
   {
      snprintf(out_buf, (size_t)out_cap, "%s", s);
   }
   free(s);
   cJSON_Delete(resp);
   return status;
}

int handle_get_code_graph_surprising_route(const char *method, const char *query_string,
                                           char *out_buf, int out_cap)
{
   if (strcmp(method, "GET") != 0)
      return code_method_not_allowed(out_buf, out_cap);
   return handle_get_code_graph_surprising(query_string, out_buf, out_cap);
}

int handle_get_code_graph_hubs_route(const char *method, const char *query_string, char *out_buf,
                                     int out_cap)
{
   if (strcmp(method, "GET") != 0)
      return code_method_not_allowed(out_buf, out_cap);
   return handle_get_code_graph_hubs(query_string, out_buf, out_cap);
}
