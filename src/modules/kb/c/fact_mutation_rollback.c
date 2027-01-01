/* fact_mutation_rollback.c: commit/ingest-run preview, atomic rollback, and
 * governed semantic-fact erasure. Split from fact_mutation.c. */
#include "fact_mutation_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fm_scan_commit_changes(aimee_pg_stmt_t *st, fact_commit_change_t *out, int max,
                                  char err[FM_ERRBUF])
{
   int n = 0;
   while (n < max && aimee_pg_step(st, err, FM_ERRBUF) == AIMEE_PG_ROW)
   {
      memset(&out[n], 0, sizeof(out[n]));
      out[n].assertion_id = aimee_pg_column_int64(st, 0);
      fm_copy(out[n].object_kind, sizeof(out[n].object_kind), aimee_pg_column_text(st, 1));
      fm_copy(out[n].object_key, sizeof(out[n].object_key), aimee_pg_column_text(st, 2));
      fm_copy(out[n].action, sizeof(out[n].action), aimee_pg_column_text(st, 3));
      fm_copy(out[n].before_lifecycle, sizeof(out[n].before_lifecycle),
              aimee_pg_column_text(st, 4));
      fm_copy(out[n].after_lifecycle, sizeof(out[n].after_lifecycle), aimee_pg_column_text(st, 5));
      out[n].before_authority_rank = aimee_pg_column_int(st, 6);
      out[n].after_authority_rank = aimee_pg_column_int(st, 7);
      out[n].existed_before = aimee_pg_column_int(st, 8);
      out[n].existed_after = aimee_pg_column_int(st, 9);
      fm_copy(out[n].detail, sizeof(out[n].detail), aimee_pg_column_text(st, 10));
      n++;
   }
   return n;
}

static void fm_read_rollback_item(aimee_pg_stmt_t *q, fm_rollback_item_t *it)
{
   memset(it, 0, sizeof(*it));
   it->id = aimee_pg_column_int64(q, 0);
   fm_copy(it->kind, sizeof(it->kind), aimee_pg_column_text(q, 1));
   fm_copy(it->key, sizeof(it->key), aimee_pg_column_text(q, 2));
   fm_copy(it->action, sizeof(it->action), aimee_pg_column_text(q, 3));
   it->existed = aimee_pg_column_int(q, 4);
   it->before.found = it->existed;
   it->before.id = it->id;
   fm_copy(it->before.lifecycle, sizeof(it->before.lifecycle), aimee_pg_column_text(q, 5));
   fm_copy(it->before.superseded_at, sizeof(it->before.superseded_at), aimee_pg_column_text(q, 6));
   fm_copy(it->before.invalidated_at, sizeof(it->before.invalidated_at),
           aimee_pg_column_text(q, 7));
   it->before.suppressed = aimee_pg_column_int(q, 8);
   it->before.confidence = aimee_pg_column_double(q, 9);
   it->before.authority_rank = aimee_pg_column_int(q, 10);
   it->before.version = aimee_pg_column_int(q, 11);
}

int kb_store_fact_commit_preview(const char *commit_id, fact_commit_change_t *out, int max)
{
   if (!commit_id || !commit_id[0] || !out || max <= 0)
      return -1;
   void *conn = kb_store_conn();
   if (!conn)
      return -1;
   char err[FM_ERRBUF] = "";
   aimee_pg_stmt_t *st = aimee_pg_prepare(
       conn,
       "SELECT assertion_id,object_kind,object_key,action,before_lifecycle,after_lifecycle,"
       " before_authority_rank,after_authority_rank,existed_before,existed_after,diff_detail"
       " FROM fact_graph_changes"
       " WHERE commit_id=?1 ORDER BY id LIMIT ?2",
       err, sizeof(err));
   if (!st)
      return -1;
   aimee_pg_bind_text(st, "?1", commit_id);
   aimee_pg_bind_int(st, "?2", max);
   int n = fm_scan_commit_changes(st, out, max, err);
   aimee_pg_finalize(st);
   return n;
}

int kb_store_fact_ingest_run_preview(const char *ingest_run_id, fact_commit_change_t *out, int max)
{
   if (!ingest_run_id || !ingest_run_id[0] || !out || max <= 0)
      return -1;
   void *conn = kb_store_conn();
   if (!conn)
      return -1;
   char err[FM_ERRBUF] = "";
   aimee_pg_stmt_t *st = aimee_pg_prepare(
       conn,
       "SELECT ch.assertion_id,ch.object_kind,ch.object_key,ch.action,ch.before_lifecycle,"
       " ch.after_lifecycle,ch.before_authority_rank,ch.after_authority_rank,"
       " ch.existed_before,ch.existed_after,ch.diff_detail FROM fact_graph_changes ch"
       " JOIN fact_graph_commits c ON c.commit_id=ch.commit_id"
       " WHERE c.parent_commit_id=?1 ORDER BY ch.id LIMIT ?2",
       err, sizeof(err));
   if (!st)
      return -1;
   aimee_pg_bind_text(st, "?1", ingest_run_id);
   aimee_pg_bind_int(st, "?2", max);
   int n = fm_scan_commit_changes(st, out, max, err);
   aimee_pg_finalize(st);
   return n;
}

/* Reverse the external graph transitions registered by the ontology and entity
 * modules without leaving this transaction.  The object key is deliberately a
 * stable surrogate (relation name or merge id), never assertion content. */
static int fm_rollback_external(void *conn, const char *kind, const char *key, const char *action)
{
   char err[FM_ERRBUF] = "";
   if (strcmp(kind, "relation") == 0 &&
       (strcmp(action, "promote") == 0 || strcmp(action, "map") == 0 ||
        strcmp(action, "reject") == 0))
   {
      aimee_pg_stmt_t *st = aimee_pg_prepare(
          conn,
          "UPDATE ontology_evaluations SET status='pending',mapped_to='',decided_at=''"
          " WHERE rel_type=?1",
          err, sizeof(err));
      if (!st)
         return -1;
      aimee_pg_bind_text(st, "?1", key);
      int ok =
          aimee_pg_step(st, err, sizeof(err)) == AIMEE_PG_DONE && aimee_pg_stmt_changes(st) == 1;
      aimee_pg_finalize(st);
      if (!ok)
         return -1;
      st = aimee_pg_prepare(conn, "UPDATE rel_types SET status='provisional' WHERE rel_type=?1",
                            err, sizeof(err));
      if (!st)
         return -1;
      aimee_pg_bind_text(st, "?1", key);
      ok = aimee_pg_step(st, err, sizeof(err)) == AIMEE_PG_DONE;
      aimee_pg_finalize(st);
      return ok ? 0 : -1;
   }
   if (strcmp(kind, "entity_merge") != 0)
      return -1;
   char *end = NULL;
   long long merge_id = strtoll(key, &end, 10);
   if (merge_id <= 0 || !end || *end)
      return -1;
   aimee_pg_stmt_t *q = aimee_pg_prepare(
       conn, "SELECT from_id,into_id,undone FROM entity_merges WHERE id=?1 LIMIT 1", err,
       sizeof(err));
   if (!q)
      return -1;
   aimee_pg_bind_int64(q, "?1", (int64_t)merge_id);
   int64_t from_id = 0, into_id = 0;
   int undone = -1;
   if (aimee_pg_step(q, err, sizeof(err)) == AIMEE_PG_ROW)
   {
      from_id = aimee_pg_column_int64(q, 0);
      into_id = aimee_pg_column_int64(q, 1);
      undone = aimee_pg_column_int(q, 2);
   }
   aimee_pg_finalize(q);
   if (from_id <= 0 || into_id <= 0)
      return -1;
   int rollback_merge = strcmp(action, "merge") == 0;
   if ((!rollback_merge && strcmp(action, "unmerge") != 0) || (rollback_merge && undone != 0) ||
       (!rollback_merge && undone != 1))
      return -1;
   const char *sql = rollback_merge
                         ? "UPDATE entity_registry SET status='active',merged_into=0"
                           " WHERE canonical_id=?1 AND status='merged' AND merged_into=?2"
                         : "UPDATE entity_registry SET status='merged',merged_into=?2"
                           " WHERE canonical_id=?1 AND status='active'";
   aimee_pg_stmt_t *u = aimee_pg_prepare(conn, sql, err, sizeof(err));
   if (!u)
      return -1;
   aimee_pg_bind_int64(u, "?1", from_id);
   aimee_pg_bind_int64(u, "?2", into_id);
   int ok = aimee_pg_step(u, err, sizeof(err)) == AIMEE_PG_DONE && aimee_pg_stmt_changes(u) == 1;
   aimee_pg_finalize(u);
   if (!ok)
      return -1;
   u = aimee_pg_prepare(conn, "UPDATE entity_merges SET undone=?2 WHERE id=?1", err, sizeof(err));
   if (!u)
      return -1;
   aimee_pg_bind_int64(u, "?1", (int64_t)merge_id);
   aimee_pg_bind_int(u, "?2", rollback_merge ? 1 : 0);
   ok = aimee_pg_step(u, err, sizeof(err)) == AIMEE_PG_DONE;
   aimee_pg_finalize(u);
   return ok ? 0 : -1;
}

static int fm_apply_rollback_item(void *conn, const fact_actor_t *actor, const char *rid,
                                  const char *now, const fm_rollback_item_t *it,
                                  const char *ext_detail, const char *row_detail)
{
   char err[FM_ERRBUF] = "";
   if (it->id == 0)
   {
      if (fm_rollback_external(conn, it->kind, it->key, it->action) != 0 ||
          fm_external_change(conn, rid, it->kind, it->key, "rollback", "applied", "restored",
                             ext_detail) != 0)
         return -1;
      return 0;
   }
   fm_state_t current;
   if (fm_load_id(conn, it->id, &current) != 0 || !current.found)
      return 0; /* erased rows cannot belong to a reversible commit */
   fm_state_t after;
   if (!it->existed)
   {
      after = current;
      fm_copy(after.lifecycle, sizeof(after.lifecycle), FACT_LIFECYCLE_INVALIDATED);
      fm_copy(after.invalidated_at, sizeof(after.invalidated_at), now);
      /* Rolling an insertion back is an operator decision about the triple,
       * not just about this commit's rows.  Record that authority so a later
       * drain that re-extracts the same triple from new text is refused by
       * the reactivate gate; the evidence-replay guard only covers an exact
       * redelivery of the same mention. */
      if ((int)actor->rank > after.authority_rank)
         after.authority_rank = (int)actor->rank;
      after.version++;
   }
   else
   {
      after = it->before;
      after.found = 1;
   }
   aimee_pg_stmt_t *u = aimee_pg_prepare(
       conn,
       "UPDATE entity_edges SET lifecycle_state=?2,superseded_at=?3,invalidated_at=?4,"
       " suppressed=?5,confidence=?6,authority_rank=?7,version=?8,commit_id=?9 WHERE id=?1",
       err, sizeof(err));
   if (!u)
      return -1;
   aimee_pg_bind_int64(u, "?1", it->id);
   aimee_pg_bind_text(u, "?2", after.lifecycle);
   aimee_pg_bind_text(u, "?3", after.superseded_at);
   aimee_pg_bind_text(u, "?4", after.invalidated_at);
   aimee_pg_bind_int(u, "?5", after.suppressed);
   aimee_pg_bind_double(u, "?6", after.confidence);
   aimee_pg_bind_int(u, "?7", after.authority_rank);
   aimee_pg_bind_int(u, "?8", after.version);
   aimee_pg_bind_text(u, "?9", rid);
   int ok = aimee_pg_step(u, err, sizeof(err)) == AIMEE_PG_DONE;
   aimee_pg_finalize(u);
   if (!ok || fm_change(conn, rid, it->id, "rollback", &current, &after, row_detail) != 0)
      return -1;
   return 0;
}

int kb_store_fact_commit_rollback(const fact_actor_t *actor, const char *target_commit,
                                  char rollback_id[FACT_COMMIT_ID_MAX])
{
   if (rollback_id)
      rollback_id[0] = '\0';
   if (!fm_actor_ok(actor) || actor->rank != FACT_ACTOR_OPERATOR || !target_commit ||
       !target_commit[0])
      return -1;
   void *conn = kb_store_conn();
   if (fm_begin(conn) != 0)
      return -1;
   char err[FM_ERRBUF] = "";
   aimee_pg_stmt_t *cq =
       aimee_pg_prepare(conn,
                        "SELECT 1 FROM fact_graph_commits WHERE commit_id=?1 AND status='applied'"
                        " AND reversible=1 LIMIT 1",
                        err, sizeof(err));
   if (!cq)
      return fm_end(conn, 0);
   aimee_pg_bind_text(cq, "?1", target_commit);
   int eligible = aimee_pg_step(cq, err, sizeof(err)) == AIMEE_PG_ROW;
   aimee_pg_finalize(cq);
   if (!eligible)
      return fm_end(conn, 0);
   /* Never replay an old before-image over a newer decision touching the same
    * assertion or external graph object.  The caller must roll back descendants
    * first, which makes rollback order explicit and deterministic. */
   cq = aimee_pg_prepare(
       conn,
       "SELECT 1 FROM fact_graph_changes t JOIN fact_graph_changes n ON n.id>t.id"
       " AND n.commit_id<>t.commit_id JOIN fact_graph_commits nc ON nc.commit_id=n.commit_id"
       " AND nc.status='applied' AND nc.operation NOT IN ('revert','fact.ingest.rollback')"
       " WHERE ((t.assertion_id>0 AND n.assertion_id=t.assertion_id)"
       " OR (t.assertion_id=0 AND n.assertion_id=0 AND n.object_kind=t.object_kind"
       " AND n.object_key=t.object_key)) AND t.commit_id=?1 LIMIT 1",
       err, sizeof(err));
   if (!cq)
      return fm_end(conn, 0);
   aimee_pg_bind_text(cq, "?1", target_commit);
   int has_descendant = aimee_pg_step(cq, err, sizeof(err)) == AIMEE_PG_ROW;
   aimee_pg_finalize(cq);
   if (has_descendant)
      return fm_end(conn, 0);
   char rid[FACT_COMMIT_ID_MAX];
   if (fm_commit_open(conn, actor, "revert", 1, rid) != 0)
      return fm_end(conn, 0);
   aimee_pg_stmt_t *revert_link = aimee_pg_prepare(
       conn, "UPDATE fact_graph_commits SET reverts_changeset=?2 WHERE commit_id=?1", err,
       sizeof(err));
   if (!revert_link)
      return fm_end(conn, 0);
   aimee_pg_bind_text(revert_link, "?1", rid);
   aimee_pg_bind_text(revert_link, "?2", target_commit);
   int linked = aimee_pg_step(revert_link, err, sizeof(err)) == AIMEE_PG_DONE;
   aimee_pg_finalize(revert_link);
   if (!linked)
      return fm_end(conn, 0);

   aimee_pg_stmt_t *q = aimee_pg_prepare(
       conn,
       "SELECT "
       "assertion_id,object_kind,object_key,action,existed_before,before_lifecycle,before_"
       "superseded_at,"
       " before_invalidated_at,before_suppressed,before_confidence,before_authority_rank,"
       " before_version FROM fact_graph_changes WHERE commit_id=?1 ORDER BY id DESC",
       err, sizeof(err));
   if (!q)
      return fm_end(conn, 0);
   aimee_pg_bind_text(q, "?1", target_commit);
   fm_rollback_item_t items[FM_STATE_MAX];
   int n = 0;
   while (n < FM_STATE_MAX && aimee_pg_step(q, err, sizeof(err)) == AIMEE_PG_ROW)
      fm_read_rollback_item(q, &items[n++]);
   aimee_pg_finalize(q);
   char now[32];
   fm_now(now);
   for (int i = 0; i < n; i++)
   {
      if (fm_apply_rollback_item(conn, actor, rid, now, &items[i], "external batch rollback",
                                 "batch rollback") != 0)
         return fm_end(conn, 0);
   }
   aimee_pg_stmt_t *ev = aimee_pg_prepare(
       conn, "UPDATE fact_evidence SET invalidated_at=?2 WHERE commit_id=?1 AND invalidated_at=''",
       err, sizeof(err));
   if (!ev)
      return fm_end(conn, 0);
   aimee_pg_bind_text(ev, "?1", target_commit);
   aimee_pg_bind_text(ev, "?2", now);
   int ok = aimee_pg_step(ev, err, sizeof(err)) == AIMEE_PG_DONE;
   aimee_pg_finalize(ev);
   aimee_pg_stmt_t *mark = aimee_pg_prepare(
       conn,
       "UPDATE fact_graph_commits SET status='reverted',rolled_back_at=?2,rolled_back_by=?3"
       " WHERE commit_id=?1 AND status='applied'",
       err, sizeof(err));
   if (!mark)
      return fm_end(conn, 0);
   aimee_pg_bind_text(mark, "?1", target_commit);
   aimee_pg_bind_text(mark, "?2", now);
   aimee_pg_bind_text(mark, "?3", actor->principal);
   ok = ok && aimee_pg_step(mark, err, sizeof(err)) == AIMEE_PG_DONE;
   aimee_pg_finalize(mark);
   if (!ok || fm_commit_finish(conn, actor, rid, "revert", target_commit, "applied") != 0 ||
       fm_end(conn, 1) != 0)
      return -1;
   if (rollback_id)
      fm_copy(rollback_id, FACT_COMMIT_ID_MAX, rid);
   return n;
}

int kb_store_fact_ingest_run_rollback(const fact_actor_t *actor, const char *ingest_run_id,
                                      char rollback_id[FACT_COMMIT_ID_MAX])
{
   if (rollback_id)
      rollback_id[0] = '\0';
   if (!fm_actor_ok(actor) || actor->rank != FACT_ACTOR_OPERATOR || !ingest_run_id ||
       !ingest_run_id[0])
      return -1;
   void *conn = kb_store_conn();
   if (fm_begin(conn) != 0)
      return -1;
   char err[FM_ERRBUF] = "";

   /* Every member must still be an applied reversible commit.  Mixing an
    * already-rolled-back member into a run would make the batch non-atomic. */
   aimee_pg_stmt_t *cq = aimee_pg_prepare(
       conn,
       "SELECT COUNT(*),SUM(CASE WHEN status='applied' AND reversible=1 THEN 1 ELSE 0 END)"
       " FROM fact_graph_commits WHERE parent_commit_id=?1",
       err, sizeof(err));
   if (!cq)
      return fm_end(conn, 0);
   aimee_pg_bind_text(cq, "?1", ingest_run_id);
   int total = 0, eligible = 0;
   if (aimee_pg_step(cq, err, sizeof(err)) == AIMEE_PG_ROW)
   {
      total = aimee_pg_column_int(cq, 0);
      eligible = aimee_pg_column_int(cq, 1);
   }
   aimee_pg_finalize(cq);
   if (total <= 0 || total != eligible)
      return fm_end(conn, 0);

   /* Changes made after the run to any touched object must be rolled back
    * first.  Later changes inside this same run are intentionally allowed and
    * are replayed in reverse global order below. */
   cq = aimee_pg_prepare(
       conn,
       "SELECT 1 FROM fact_graph_changes t"
       " JOIN fact_graph_commits tc ON tc.commit_id=t.commit_id"
       " JOIN fact_graph_changes n ON n.id>t.id AND ((t.assertion_id>0 AND"
       " n.assertion_id=t.assertion_id) OR (t.assertion_id=0 AND n.assertion_id=0 AND"
       " n.object_kind=t.object_kind AND n.object_key=t.object_key))"
       " JOIN fact_graph_commits nc ON nc.commit_id=n.commit_id"
       " WHERE tc.parent_commit_id=?1 AND nc.status='applied'"
       " AND nc.operation NOT IN ('revert','fact.ingest.rollback')"
       " AND nc.parent_commit_id<>?1 LIMIT 1",
       err, sizeof(err));
   if (!cq)
      return fm_end(conn, 0);
   aimee_pg_bind_text(cq, "?1", ingest_run_id);
   int has_descendant = aimee_pg_step(cq, err, sizeof(err)) == AIMEE_PG_ROW;
   aimee_pg_finalize(cq);
   if (has_descendant)
      return fm_end(conn, 0);

   char rid[FACT_COMMIT_ID_MAX];
   if (fm_commit_open(conn, actor, "fact.ingest.rollback", 1, rid) != 0)
      return fm_end(conn, 0);

   aimee_pg_stmt_t *q = aimee_pg_prepare(
       conn,
       "SELECT ch.assertion_id,ch.object_kind,ch.object_key,ch.action,ch.existed_before,"
       " ch.before_lifecycle,ch.before_superseded_at,ch.before_invalidated_at,"
       " ch.before_suppressed,ch.before_confidence,ch.before_authority_rank,ch.before_version"
       " FROM fact_graph_changes ch JOIN fact_graph_commits c ON c.commit_id=ch.commit_id"
       " WHERE c.parent_commit_id=?1 ORDER BY ch.id DESC",
       err, sizeof(err));
   if (!q)
      return fm_end(conn, 0);
   aimee_pg_bind_text(q, "?1", ingest_run_id);
   fm_rollback_item_t *items = NULL;
   int n = 0, cap = 0, load_ok = 1;
   for (;;)
   {
      aimee_pg_step_t step = aimee_pg_step(q, err, sizeof(err));
      if (step == AIMEE_PG_DONE)
         break;
      if (step != AIMEE_PG_ROW)
      {
         load_ok = 0;
         break;
      }
      if (n == cap)
      {
         int next = cap ? cap * 2 : 32;
         fm_rollback_item_t *grown = realloc(items, (size_t)next * sizeof(*items));
         if (!grown)
         {
            load_ok = 0;
            break;
         }
         items = grown;
         cap = next;
      }
      fm_read_rollback_item(q, &items[n++]);
   }
   aimee_pg_finalize(q);
   if (!load_ok || n <= 0)
   {
      free(items);
      return fm_end(conn, 0);
   }

   char now[32];
   fm_now(now);
   for (int i = 0; i < n; i++)
   {
      if (fm_apply_rollback_item(conn, actor, rid, now, &items[i], "atomic ingest-run rollback",
                                 "atomic ingest-run rollback") != 0)
      {
         free(items);
         return fm_end(conn, 0);
      }
   }
   free(items);

   aimee_pg_stmt_t *st = aimee_pg_prepare(
       conn,
       "UPDATE fact_evidence SET invalidated_at=?2 WHERE ingest_run_id=?1 AND invalidated_at=''",
       err, sizeof(err));
   if (!st)
      return fm_end(conn, 0);
   aimee_pg_bind_text(st, "?1", ingest_run_id);
   aimee_pg_bind_text(st, "?2", now);
   int ok = aimee_pg_step(st, err, sizeof(err)) == AIMEE_PG_DONE;
   aimee_pg_finalize(st);
   st = aimee_pg_prepare(
       conn,
       "UPDATE fact_graph_commits SET status='rolled_back',rolled_back_at=?2,rolled_back_by=?3"
       " WHERE parent_commit_id=?1 AND status='applied'",
       err, sizeof(err));
   if (!st)
      return fm_end(conn, 0);
   aimee_pg_bind_text(st, "?1", ingest_run_id);
   aimee_pg_bind_text(st, "?2", now);
   aimee_pg_bind_text(st, "?3", actor->principal);
   ok = ok && aimee_pg_step(st, err, sizeof(err)) == AIMEE_PG_DONE &&
        aimee_pg_stmt_changes(st) == total;
   aimee_pg_finalize(st);
   if (!ok ||
       fm_commit_finish(conn, actor, rid, "fact.ingest.rollback", ingest_run_id, "applied") != 0 ||
       fm_end(conn, 1) != 0)
      return -1;
   if (rollback_id)
      fm_copy(rollback_id, FACT_COMMIT_ID_MAX, rid);
   return n;
}

int kb_store_fact_erasure_preview(const char *source, const char *relation, const char *target,
                                  fact_erasure_impact_t *out)
{
   if (!out)
      return -1;
   memset(out, 0, sizeof(*out));
   if (!source || !source[0])
      return -1;
   void *conn = kb_store_conn();
   if (!conn)
      return -1;
   char sql[768], err[FM_ERRBUF] = "";
   if (fm_selector_sql(sql, sizeof(sql), "SELECT COUNT(*) FROM entity_edges", "", relation,
                       target) != 0)
      return -1;
   aimee_pg_stmt_t *q = aimee_pg_prepare(conn, sql, err, sizeof(err));
   if (!q)
      return -1;
   fm_bind_selector(q, source, relation, target);
   if (aimee_pg_step(q, err, sizeof(err)) == AIMEE_PG_ROW)
      out->assertion_count = aimee_pg_column_int(q, 0);
   aimee_pg_finalize(q);

   /* Evidence impact uses the same selector through its assertion join. */
   snprintf(sql, sizeof(sql),
            "SELECT COUNT(*) FROM fact_evidence fe JOIN entity_edges e ON e.id=fe.assertion_id"
            " WHERE e.source=?1 AND e.edge_class='semantic'%s%s",
            relation && relation[0] ? " AND e.relation=?2" : "",
            target && target[0]
                ? (relation && relation[0] ? " AND e.target=?3" : " AND e.target=?2")
                : "");
   q = aimee_pg_prepare(conn, sql, err, sizeof(err));
   if (!q)
      return -1;
   fm_bind_selector(q, source, relation, target);
   if (aimee_pg_step(q, err, sizeof(err)) == AIMEE_PG_ROW)
      out->evidence_count = aimee_pg_column_int(q, 0);
   aimee_pg_finalize(q);
   snprintf(out->residual_data, sizeof(out->residual_data),
            "removes assertion and evidence rows; retains content-free graph commit ids and WORM "
            "audit; entity aliases, replicas, backups, exports, and external vector stores are not "
            "automatically erased; derived profile views update immediately");
   return 0;
}

int kb_store_fact_erasure_execute(const fact_actor_t *actor, const char *source,
                                  const char *relation, const char *target,
                                  fact_erasure_impact_t *out, char commit_id[FACT_COMMIT_ID_MAX])
{
   if (commit_id)
      commit_id[0] = '\0';
   if (!fm_actor_ok(actor) || actor->rank != FACT_ACTOR_OPERATOR || !source || !source[0] || !out)
      return -1;
   void *conn = kb_store_conn();
   if (fm_begin(conn) != 0)
      return -1;
   /* Recompute the impact inside the erasure transaction.  The public preview
    * remains advisory; this report is the cascade actually authorized. */
   if (kb_store_fact_erasure_preview(source, relation, target, out) != 0)
      return fm_end(conn, 0);
   char cid[FACT_COMMIT_ID_MAX];
   if (fm_commit_open(conn, actor, "fact.erase", 0, cid) != 0)
      return fm_end(conn, 0);
   char sql[768], err[FM_ERRBUF] = "", now[32];
   fm_now(now);
   if (fm_selector_sql(sql, sizeof(sql), "DELETE FROM entity_edges", "", relation, target) != 0)
      return fm_end(conn, 0);
   aimee_pg_stmt_t *del = aimee_pg_prepare(conn, sql, err, sizeof(err));
   if (!del)
      return fm_end(conn, 0);
   fm_bind_selector(del, source, relation, target);
   int ok = aimee_pg_step(del, err, sizeof(err)) == AIMEE_PG_DONE;
   int removed = aimee_pg_stmt_changes(del);
   aimee_pg_finalize(del);
   if (!ok || removed != out->assertion_count)
      return fm_end(conn, 0);
   aimee_pg_stmt_t *ri = aimee_pg_prepare(
       conn,
       "INSERT INTO fact_erasure_reports(commit_id,selector,assertion_count,evidence_count,"
       " residual_data,completed_at) VALUES(?1,?2,?3,?4,?5,?6)",
       err, sizeof(err));
   if (!ri)
      return fm_end(conn, 0);
   /* Selector contains only the subject label; relation/target content is not
    * retained after an erasure. */
   aimee_pg_bind_text(ri, "?1", cid);
   aimee_pg_bind_text(ri, "?2", "semantic assertion selector (content erased)");
   aimee_pg_bind_int(ri, "?3", out->assertion_count);
   aimee_pg_bind_int(ri, "?4", out->evidence_count);
   aimee_pg_bind_text(ri, "?5", out->residual_data);
   aimee_pg_bind_text(ri, "?6", now);
   ok = aimee_pg_step(ri, err, sizeof(err)) == AIMEE_PG_DONE;
   aimee_pg_finalize(ri);
   if (!ok || fm_commit_finish(conn, actor, cid, "fact.erase", "erased-selector", "erased") != 0 ||
       fm_end(conn, 1) != 0)
      return -1;
   if (commit_id)
      fm_copy(commit_id, FACT_COMMIT_ID_MAX, cid);
   return removed;
}
