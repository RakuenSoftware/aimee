/* kb_graph_analytics.c: thin compatibility shim delegating to ouroboros-codec graph.h. */
#include "kb_graph_analytics.h"
#include <ouroboros/codec/graph.h>

_Static_assert(sizeof(kb_graph_edge_t) == sizeof(ouro_graph_edge_t), "edge layout");
_Static_assert(sizeof(kb_graph_reledge_t) == sizeof(ouro_graph_reledge_t), "reledge layout");
_Static_assert(sizeof(kb_graph_hub_t) == sizeof(ouro_graph_hub_t), "hub layout");
_Static_assert(sizeof(kb_graph_pair_t) == sizeof(ouro_graph_pair_t), "pair layout");
_Static_assert(sizeof(kb_graph_surprising_t) == sizeof(ouro_graph_surprising_t),
               "surprising layout");
_Static_assert(sizeof(kb_graph_community_t) == sizeof(ouro_graph_community_t), "community layout");
_Static_assert(sizeof(kb_graph_cycle_t) == sizeof(ouro_graph_cycle_t), "cycle layout");
_Static_assert(sizeof(kb_graph_bridge_t) == sizeof(ouro_graph_bridge_t), "bridge layout");
_Static_assert(sizeof(kb_graph_cohesion_t) == sizeof(ouro_graph_cohesion_t), "cohesion layout");
_Static_assert(sizeof(kb_graph_diff_entry_t) == sizeof(ouro_graph_diff_entry_t), "diff layout");

int kb_graph_hubs(const kb_graph_edge_t *edges, int n_edges, kb_graph_hub_t *out, int max)
{
   return ouro_graph_hubs((const ouro_graph_edge_t *)edges, n_edges, (ouro_graph_hub_t *)out, max);
}

int kb_graph_hubs_ranked(const kb_graph_edge_t *edges, int n_edges, kb_graph_hub_t *out, int max,
                         kb_hub_mode_t mode)
{
   return ouro_graph_hubs_ranked((const ouro_graph_edge_t *)edges, n_edges, (ouro_graph_hub_t *)out,
                                 max, (ouro_hub_mode_t)mode);
}

int kb_graph_is_container(const char *node)
{
   return ouro_graph_is_container(node);
}

int kb_graph_shortest_hops(const kb_graph_edge_t *edges, int n_edges, const char *src,
                           const char *dst)
{
   return ouro_graph_shortest_hops((const ouro_graph_edge_t *)edges, n_edges, src, dst);
}

int kb_graph_surprising(const kb_graph_edge_t *edges, int n_edges, const kb_graph_pair_t *pairs,
                        int n_pairs, double sim_percentile, int d_min, kb_graph_surprising_t *out,
                        int max)
{
   return ouro_graph_surprising((const ouro_graph_edge_t *)edges, n_edges,
                                (const ouro_graph_pair_t *)pairs, n_pairs, sim_percentile, d_min,
                                (ouro_graph_surprising_t *)out, max);
}

int kb_surprising_precision_suppress(int judged, int confirmed, int min_samples, double floor)
{
   return ouro_graph_surprising_precision_suppress(judged, confirmed, min_samples, floor);
}

int kb_graph_communities(const kb_graph_edge_t *edges, int n_edges, kb_graph_community_t *out,
                         int max)
{
   return ouro_graph_communities((const ouro_graph_edge_t *)edges, n_edges,
                                 (ouro_graph_community_t *)out, max);
}

int kb_graph_cycles(const kb_graph_reledge_t *edges, int n_edges, kb_graph_cycle_t *out, int max,
                    int *truncated)
{
   return ouro_graph_cycles((const ouro_graph_reledge_t *)edges, n_edges, (ouro_graph_cycle_t *)out,
                            max, truncated);
}

int kb_graph_bridges(const kb_graph_edge_t *edges, int n_edges, kb_graph_bridge_t *out, int max,
                     int *approximate)
{
   return ouro_graph_bridges((const ouro_graph_edge_t *)edges, n_edges, (ouro_graph_bridge_t *)out,
                             max, approximate);
}

int kb_graph_cohesion(const kb_graph_edge_t *edges, int n_edges, const kb_graph_community_t *comm,
                      int n_comm, int min_size, kb_graph_cohesion_t *out, int max)
{
   return ouro_graph_cohesion((const ouro_graph_edge_t *)edges, n_edges,
                              (const ouro_graph_community_t *)comm, n_comm, min_size,
                              (ouro_graph_cohesion_t *)out, max);
}

int kb_graph_community_remap(const kb_graph_community_t *old_comm, int n_old,
                             const kb_graph_community_t *new_comm, int n_new,
                             kb_graph_community_t *out, int max)
{
   return ouro_graph_community_remap((const ouro_graph_community_t *)old_comm, n_old,
                                     (const ouro_graph_community_t *)new_comm, n_new,
                                     (ouro_graph_community_t *)out, max);
}

int kb_graph_diff(const kb_graph_reledge_t *old_edges, int n_old_edges,
                  const kb_graph_community_t *old_comm, int n_old_comm,
                  const kb_graph_reledge_t *new_edges, int n_new_edges,
                  const kb_graph_community_t *new_comm, int n_new_comm, kb_graph_diff_entry_t *out,
                  int max, int *truncated)
{
   return ouro_graph_diff((const ouro_graph_reledge_t *)old_edges, n_old_edges,
                          (const ouro_graph_community_t *)old_comm, n_old_comm,
                          (const ouro_graph_reledge_t *)new_edges, n_new_edges,
                          (const ouro_graph_community_t *)new_comm, n_new_comm,
                          (ouro_graph_diff_entry_t *)out, max, truncated);
}
