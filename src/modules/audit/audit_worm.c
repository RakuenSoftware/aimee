/* Thin compatibility adapter forwarding aimee/audit/audit_worm.h to
 * ouroboros-audit (ouroboros/audit/worm.h), binding aimee_home(),
 * AIMEE_AUDIT_RECOVERY_EPOCH, WORM_LOOKUP_INDEX_SQL, and the cJSON receipt
 * query helpers. */
#include <aimee/audit/audit_worm.h>
#include <ouroboros/audit/worm.h>

#include <dirent.h>
#include <limits.h>
#include <pthread.h>
#include <sqlite3.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "aimee_home.h"
#include "audit_worm_sql.h"
#include "cJSON.h"

static pthread_rwlock_t g_worm_rw = PTHREAD_RWLOCK_INITIALIZER;
static ouro_worm_t *g_worm = NULL;
static char g_worm_path[1024] = "";
static int g_worm_is_default_live = 0;
static _Atomic unsigned long g_worm_appends = 0;

#define AUDIT_WORM_ONLINE_ROTATE_CHECK_EVERY 10000UL

static void fill_aimee_worm_config(ouro_worm_config_t *cfg, char key_path[1024],
                                   char seal_dir[1024])
{
   snprintf(key_path, 1024, "%s/.audit-chain-key", aimee_home());
   snprintf(seal_dir, 1024, "%s/audit", aimee_home());
   cfg->domain_v1 = AUDIT_WORM_DOMAIN;
   cfg->domain_v2 = AUDIT_WORM_DOMAIN_V2;
   cfg->key_path = key_path;
   cfg->seal_dir = seal_dir;
   cfg->extra_index_sql = WORM_LOOKUP_INDEX_SQL;
}

static ouro_worm_t *worm_open_locked(const char *db_path, int is_default_live)
{
   if (g_worm)
      return g_worm;
   char key_path[1024], seal_dir[1024];
   ouro_worm_config_t cfg;
   fill_aimee_worm_config(&cfg, key_path, seal_dir);
   g_worm = ouro_worm_open(db_path, &cfg);
   if (g_worm)
   {
      snprintf(g_worm_path, sizeof g_worm_path, "%s", db_path);
      g_worm_is_default_live = is_default_live;
   }
   return g_worm;
}

#define AUDIT_WORM_DEFAULT_ROTATE_BYTES (512ULL * 1024ULL * 1024ULL)
#define AUDIT_WORM_KEEP_SEALED          4

static int cmp_str_asc(const void *a, const void *b)
{
   const char *const *sa = (const char *const *)a;
   const char *const *sb = (const char *const *)b;
   return strcmp(*sa, *sb);
}

static void worm_prune_sealed_archives(const char *seal_dir)
{
   DIR *d = opendir(seal_dir);
   if (!d)
      return;
   char *names[256];
   size_t count = 0;
   struct dirent *e;
   while ((e = readdir(d)) != NULL && count < 256)
   {
      size_t len = strlen(e->d_name);
      if (strncmp(e->d_name, "audit-sealed-", 13) == 0 && len > 16 &&
          strcmp(e->d_name + len - 3, ".db") == 0)
      {
         char *dup = strdup(e->d_name);
         if (dup)
            names[count++] = dup;
      }
   }
   closedir(d);
   if (count > AUDIT_WORM_KEEP_SEALED)
   {
      qsort(names, count, sizeof names[0], cmp_str_asc);
      for (size_t i = 0; i < count - AUDIT_WORM_KEEP_SEALED; ++i)
      {
         char full[1280];
         if (snprintf(full, sizeof full, "%s/%s", seal_dir, names[i]) < (int)sizeof full)
            (void)unlink(full);
      }
   }
   for (size_t i = 0; i < count; ++i)
      free(names[i]);
}

static void worm_maybe_rotate_locked(const char *db_path)
{
   struct stat st;
   if (stat(db_path, &st) != 0 || (unsigned long long)st.st_size < AUDIT_WORM_DEFAULT_ROTATE_BYTES)
      return;
   char key_path[1024], seal_dir[1024], sealed[1024] = "";
   ouro_worm_config_t cfg;
   fill_aimee_worm_config(&cfg, key_path, seal_dir);
   ouro_worm_t *w = ouro_worm_open(db_path, &cfg);
   if (!w)
      return;
   int imm = 0;
   int rc = ouro_worm_seal(w, sealed, sizeof sealed, &imm);
   ouro_worm_close(w);
   if (rc != 0)
      return;
   char wal[1040], shm[1040];
   snprintf(wal, sizeof wal, "%s-wal", db_path);
   snprintf(shm, sizeof shm, "%s-shm", db_path);
   (void)unlink(db_path);
   (void)unlink(wal);
   (void)unlink(shm);
   worm_prune_sealed_archives(seal_dir);
   fprintf(stderr, "audit_worm: rotated %s (%llu MiB) -> %s\n", db_path,
           (unsigned long long)st.st_size >> 20, sealed);
}

static ouro_worm_t *worm_open_locked_default(void)
{
   if (g_worm)
      return g_worm;
   char path[1024];
   int is_default_live = 0;
   const char *epoch = getenv("AIMEE_AUDIT_RECOVERY_EPOCH");
   if (epoch && epoch[0])
   {
      if (strlen(epoch) > 64 || strspn(epoch, "0123456789-") != strlen(epoch))
      {
         fprintf(stderr, "audit_worm: invalid recovery epoch\n");
         return NULL;
      }
      snprintf(path, sizeof path, "%s/audit/worm-recovery-%s.db", aimee_home(), epoch);
   }
   else
   {
      snprintf(path, sizeof path, "%s/audit/worm-live.db", aimee_home());
      worm_maybe_rotate_locked(path);
      is_default_live = 1;
   }
   return worm_open_locked(path, is_default_live);
}

/* Acquire a shared rwlock on g_worm, lazily opening the default DB under wrlock
 * if needed. Caller MUST call worm_release() whenever a non-NULL handle is
 * returned. This allows online rotation and close to take wrlock safely without
 * any concurrent reader/writer use-after-free. */
static ouro_worm_t *worm_acquire_rd(void)
{
   pthread_rwlock_rdlock(&g_worm_rw);
   if (g_worm)
      return g_worm;
   pthread_rwlock_unlock(&g_worm_rw);

   pthread_rwlock_wrlock(&g_worm_rw);
   if (!g_worm)
      (void)worm_open_locked_default();
   pthread_rwlock_unlock(&g_worm_rw);

   pthread_rwlock_rdlock(&g_worm_rw);
   if (!g_worm)
   {
      pthread_rwlock_unlock(&g_worm_rw);
      return NULL;
   }
   return g_worm;
}

static void worm_release(void)
{
   pthread_rwlock_unlock(&g_worm_rw);
}

static void worm_maybe_rotate_online(void)
{
   unsigned long n = atomic_fetch_add_explicit(&g_worm_appends, 1, memory_order_relaxed) + 1;
   if (n % AUDIT_WORM_ONLINE_ROTATE_CHECK_EVERY != 0)
      return;
   pthread_rwlock_wrlock(&g_worm_rw);
   if (g_worm && g_worm_is_default_live && g_worm_path[0])
   {
      struct stat st;
      if (stat(g_worm_path, &st) == 0 &&
          (unsigned long long)st.st_size >= AUDIT_WORM_DEFAULT_ROTATE_BYTES)
      {
         char key_path[1024], seal_dir[1024], sealed[1024] = "";
         ouro_worm_config_t cfg;
         fill_aimee_worm_config(&cfg, key_path, seal_dir);
         int imm = 0;
         if (ouro_worm_seal(g_worm, sealed, sizeof sealed, &imm) == 0)
         {
            ouro_worm_close(g_worm);
            g_worm = NULL;
            char wal[1040], shm[1040];
            snprintf(wal, sizeof wal, "%s-wal", g_worm_path);
            snprintf(shm, sizeof shm, "%s-shm", g_worm_path);
            (void)unlink(g_worm_path);
            (void)unlink(wal);
            (void)unlink(shm);
            worm_prune_sealed_archives(seal_dir);
            fprintf(stderr, "audit_worm: online-rotated %s (%llu MiB) -> %s\n", g_worm_path,
                    (unsigned long long)st.st_size >> 20, sealed);
            g_worm = ouro_worm_open(g_worm_path, &cfg);
         }
      }
   }
   pthread_rwlock_unlock(&g_worm_rw);
}

int audit_worm_runtime_supported(void)
{
   return ouro_worm_runtime_supported();
}

int audit_worm_init_at(const char *db_path)
{
   if (!db_path || !db_path[0])
      return -1;
   pthread_rwlock_wrlock(&g_worm_rw);
   ouro_worm_t *w = worm_open_locked(db_path, 0);
   pthread_rwlock_unlock(&g_worm_rw);
   return w ? 0 : -1;
}

int audit_worm_append(const char *actor_role, const char *actor_principal, const char *action,
                      const char *subject, const char *verdict, const char *detail)
{
   ouro_worm_t *w = worm_acquire_rd();
   if (!w)
      return -1;
   int rc = ouro_worm_append(w, actor_role, actor_principal, action, subject, verdict, detail);
   worm_release();
   if (rc == 0)
      worm_maybe_rotate_online();
   return rc;
}

int audit_worm_append_idempotent(const char *event_id, const char *ts, const char *actor_role,
                                 const char *actor_principal, const char *action,
                                 const char *subject, const char *verdict, const char *detail,
                                 long long *seq_out)
{
   ouro_worm_t *w = worm_acquire_rd();
   if (!w)
      return -1;
   int rc = ouro_worm_append_idempotent(w, event_id, ts, actor_role, actor_principal, action,
                                        subject, verdict, detail, seq_out);
   worm_release();
   if (rc == 0)
      worm_maybe_rotate_online();
   return rc;
}

int audit_worm_checkpoint(void)
{
   ouro_worm_t *w = worm_acquire_rd();
   if (!w)
      return -1;
   int rc = ouro_worm_checkpoint(w);
   worm_release();
   return rc;
}

int audit_worm_verify_chain(char *err, size_t errlen)
{
   ouro_worm_t *w = worm_acquire_rd();
   if (!w)
   {
      if (err && errlen)
         snprintf(err, errlen, "store not open");
      return -1;
   }
   int rc = ouro_worm_verify_chain(w, err, errlen);
   worm_release();
   return rc;
}

int audit_worm_verify(char *err, size_t errlen, long *head_seq, long *last_ckpt_seq)
{
   ouro_worm_t *w = worm_acquire_rd();
   if (!w)
   {
      if (err && errlen)
         snprintf(err, errlen, "store not open");
      return AUDIT_WORM_VERIFY_RED;
   }
   int rc = ouro_worm_verify(w, err, errlen, head_seq, last_ckpt_seq);
   worm_release();
   return rc;
}

int audit_worm_verified(char *err, size_t errlen, long *head_seq, long *last_ckpt_seq)
{
   pthread_rwlock_rdlock(&g_worm_rw);
   ouro_worm_t *w = g_worm;
   if (!w)
   {
      pthread_rwlock_unlock(&g_worm_rw);
      if (err && errlen)
         snprintf(err, errlen, "the WORM ledger has not passed a full verification");
      return AUDIT_WORM_VERIFY_RED;
   }
   int rc = ouro_worm_verified(w, err, errlen, head_seq, last_ckpt_seq);
   pthread_rwlock_unlock(&g_worm_rw);
   return rc;
}

int audit_worm_startup_verify(char *err, size_t errlen, long *head_seq, long *last_ckpt_seq)
{
   ouro_worm_t *w = worm_acquire_rd();
   if (!w)
   {
      if (err && errlen)
         snprintf(err, errlen, "cannot read WORM store at startup");
      return -1;
   }
   int rc = ouro_worm_startup_verify(w, err, errlen, head_seq, last_ckpt_seq);
   worm_release();
   return rc;
}

int audit_worm_verify_file(const char *db_path, char *err, size_t errlen)
{
   char key_path[1024], seal_dir[1024];
   ouro_worm_config_t cfg;
   fill_aimee_worm_config(&cfg, key_path, seal_dir);
   return ouro_worm_verify_file(db_path, &cfg, err, errlen);
}

int audit_worm_verify_restored_history(char *err, size_t errlen, long *head, long *checkpoint)
{
   if (err && errlen)
      err[0] = 0;
   if (head)
      *head = 0;
   if (checkpoint)
      *checkpoint = 0;
   const char *epoch = getenv("AIMEE_AUDIT_RECOVERY_EPOCH");
   if (!epoch || !epoch[0] || strlen(epoch) > 64 || strspn(epoch, "0123456789-") != strlen(epoch))
   {
      if (err && errlen)
         snprintf(err, errlen, "no valid recovery epoch for restored history");
      return AUDIT_WORM_VERIFY_RED;
   }
   char path[1024], key_path[1024], seal_dir[1024];
   snprintf(path, sizeof path, "%s/audit/worm-restored-%s.db", aimee_home(), epoch);
   ouro_worm_config_t cfg;
   fill_aimee_worm_config(&cfg, key_path, seal_dir);
   return ouro_worm_verify_restored_archive(path, &cfg, err, errlen, head, checkpoint);
}

int audit_worm_seal(char *out_path, size_t out_cap, int *out_immutable)
{
   ouro_worm_t *w = worm_acquire_rd();
   if (!w)
      return -1;
   int rc = ouro_worm_seal(w, out_path, out_cap, out_immutable);
   worm_release();
   return rc;
}

static int page_row_to_cjson(const ouro_worm_row_t *row, void *ctx)
{
   cJSON *arr = ctx;
   cJSON *o = cJSON_CreateObject();
   cJSON_AddNumberToObject(o, "seq", (double)row->seq);
   cJSON_AddStringToObject(o, "ts", row->ts);
   cJSON_AddStringToObject(o, "hash_version", row->hash_version);
   cJSON_AddStringToObject(o, "actor_role", row->actor_role);
   cJSON_AddStringToObject(o, "actor_principal", row->actor_principal);
   cJSON_AddStringToObject(o, "actor_issuer", row->actor_issuer);
   cJSON_AddStringToObject(o, "actor_subject", row->actor_subject);
   cJSON_AddStringToObject(o, "transport_cn", row->transport_cn);
   cJSON_AddNumberToObject(o, "team_id", (double)row->team_id);
   cJSON_AddStringToObject(o, "selected_default_from", row->selected_default_from);
   cJSON_AddStringToObject(o, "action", row->action);
   cJSON_AddStringToObject(o, "subject", row->subject);
   cJSON_AddStringToObject(o, "verdict", row->verdict);
   cJSON_AddStringToObject(o, "detail", row->detail);
   cJSON_AddStringToObject(o, "key_id", row->key_id);
   cJSON_AddItemToArray(arr, o);
   return 0;
}

cJSON *audit_worm_read_page(long offset, long limit, long *total)
{
   if (total)
      *total = 0;
   cJSON *arr = cJSON_CreateArray();
   ouro_worm_t *w = worm_acquire_rd();
   if (w)
   {
      (void)ouro_worm_read_page(w, offset, limit, total, page_row_to_cjson, arr);
      worm_release();
   }
   return arr;
}

int audit_worm_metric_snapshot(void)
{
   ouro_worm_t *w = worm_acquire_rd();
   if (!w)
      return -1;
   int rc = ouro_worm_metric_snapshot(w);
   worm_release();
   return rc;
}

long audit_worm_count(void)
{
   ouro_worm_t *w = worm_acquire_rd();
   if (!w)
      return -1;
   long rc = ouro_worm_count(w);
   worm_release();
   return rc;
}

void audit_worm_close(void)
{
   pthread_rwlock_wrlock(&g_worm_rw);
   ouro_worm_t *w = g_worm;
   g_worm = NULL;
   g_worm_path[0] = '\0';
   g_worm_is_default_live = 0;
   ouro_worm_close(w);
   pthread_rwlock_unlock(&g_worm_rw);
}

int audit_worm_dispatch_owner(char out[33])
{
   ouro_worm_t *w = worm_acquire_rd();
   if (!w)
      return -1;
   int rc = ouro_worm_dispatch_owner(w, out);
   worm_release();
   return rc;
}

/* ---- Aimee-specific memory.provider.* receipt queries over WAL reader ---- */

static long worm_seq_from(sqlite3 *db, const char *from, long head)
{
   sqlite3_stmt *q = NULL;
   long lo = 1, hi = head + 1;
   if (sqlite3_prepare_v2(db, "SELECT julianday(?1)", -1, &q, NULL) != SQLITE_OK)
      return -1;
   sqlite3_bind_text(q, 1, from, -1, SQLITE_TRANSIENT);
   int valid = sqlite3_step(q) == SQLITE_ROW && sqlite3_column_type(q, 0) != SQLITE_NULL;
   sqlite3_finalize(q);
   if (!valid)
      return -1;
   if (sqlite3_prepare_v2(db,
                          "SELECT seq, julianday(ts) >= julianday(?1) - 1.0/24 FROM audit_event "
                          "WHERE seq >= ?2 ORDER BY seq LIMIT 1",
                          -1, &q, NULL) != SQLITE_OK)
      return -1;
   while (lo < hi)
   {
      long mid = lo + (hi - lo) / 2;
      sqlite3_reset(q);
      sqlite3_bind_text(q, 1, from, -1, SQLITE_TRANSIENT);
      sqlite3_bind_int64(q, 2, mid);
      int rc = sqlite3_step(q);
      if (rc == SQLITE_DONE)
      {
         hi = mid;
         continue;
      }
      if (rc != SQLITE_ROW)
      {
         sqlite3_finalize(q);
         return -1;
      }
      long seq = (long)sqlite3_column_int64(q, 0);
      if (seq > head || sqlite3_column_int(q, 1))
         hi = mid;
      else
         lo = seq + 1;
   }
   sqlite3_finalize(q);
   return lo;
}

struct read_req_ctx
{
   const char *principal;
   const char *request_id;
   long head;
   cJSON *out;
};

static int read_req_cb(sqlite3 *db, void *opaque)
{
   struct read_req_ctx *c = opaque;
   sqlite3_stmt *q = NULL;
   int rc = SQLITE_ERROR;
   size_t bytes = 0;
   int rows = 0;
   if (sqlite3_prepare_v2(db, WORM_READ_REQUEST_SQL, -1, &q, NULL) != SQLITE_OK)
      return -1;
   sqlite3_bind_text(q, 1, c->principal, -1, SQLITE_TRANSIENT);
   sqlite3_bind_text(q, 2, c->request_id, -1, SQLITE_TRANSIENT);
   sqlite3_bind_int64(q, 3, c->head);
   while ((rc = sqlite3_step(q)) == SQLITE_ROW)
   {
      bytes += (size_t)sqlite3_column_bytes(q, 4);
      if (++rows > 64 || bytes > 196608)
      {
         sqlite3_finalize(q);
         return -1;
      }
      cJSON *row = cJSON_CreateObject();
      char seq[32];
      snprintf(seq, sizeof seq, "%lld", (long long)sqlite3_column_int64(q, 0));
      cJSON_AddStringToObject(row, "sequence", seq);
      const char *names[] = {"event_id", "action", "attempt_id", "detail", "row_hash"};
      for (int i = 0; i < 5; i++)
      {
         const char *v = (const char *)sqlite3_column_text(q, i + 1);
         cJSON_AddStringToObject(row, names[i], v ? v : "");
      }
      cJSON_AddItemToArray(c->out, row);
   }
   sqlite3_finalize(q);
   return rc == SQLITE_DONE ? 0 : -1;
}

cJSON *audit_worm_read_request_through(const char *principal, const char *request_id, long head)
{
   if (!principal || !*principal || !request_id || !*request_id || strlen(request_id) > 256 ||
       head <= 0)
      return NULL;
   ouro_worm_t *w = worm_acquire_rd();
   if (!w)
      return NULL;
   struct read_req_ctx ctx = {principal, request_id, head, cJSON_CreateArray()};
   if (!ctx.out)
   {
      worm_release();
      return NULL;
   }
   int rc = ouro_worm_with_reader(w, read_req_cb, &ctx);
   worm_release();
   if (rc != 0)
   {
      cJSON_Delete(ctx.out);
      return NULL;
   }
   return ctx.out;
}

cJSON *audit_worm_read_request(const char *principal, const char *request_id)
{
   return audit_worm_read_request_through(principal, request_id, LONG_MAX);
}

struct mem_reqs_ctx
{
   const char *principal;
   const char *from;
   const char *until;
   long head;
   int *truncated;
   cJSON *out;
};

static int mem_reqs_cb(sqlite3 *db, void *opaque)
{
   struct mem_reqs_ctx *c = opaque;
   long first = worm_seq_from(db, c->from, c->head);
   if (first < 0)
      return -1;
   sqlite3_stmt *q = NULL;
   if (sqlite3_prepare_v2(db, WORM_HEALTH_REQUESTS_SQL, -1, &q, NULL) != SQLITE_OK)
      return -1;
   sqlite3_bind_text(q, 1, c->principal, -1, SQLITE_TRANSIENT);
   sqlite3_bind_text(q, 2, c->from, -1, SQLITE_TRANSIENT);
   sqlite3_bind_text(q, 3, c->until, -1, SQLITE_TRANSIENT);
   sqlite3_bind_int64(q, 4, c->head);
   sqlite3_bind_int64(q, 5, first);
   int rc = SQLITE_ERROR;
   while ((rc = sqlite3_step(q)) == SQLITE_ROW)
   {
      if (cJSON_GetArraySize(c->out) == 256)
      {
         *c->truncated = 1;
         break;
      }
      const char *id = (const char *)sqlite3_column_text(q, 0);
      if (!id || !*id || strlen(id) > 256)
      {
         sqlite3_finalize(q);
         return -1;
      }
      cJSON_AddItemToArray(c->out, cJSON_CreateString(id));
   }
   sqlite3_finalize(q);
   return (rc == SQLITE_DONE || *c->truncated) ? 0 : -1;
}

cJSON *audit_worm_memory_requests(const char *principal, const char *from, const char *until,
                                  long head, int *truncated)
{
   if (!principal || !*principal || !from || !until || head < 0 || !truncated)
      return NULL;
   *truncated = 0;
   ouro_worm_t *w = worm_acquire_rd();
   if (!w)
      return NULL;
   struct mem_reqs_ctx ctx = {principal, from, until, head, truncated, cJSON_CreateArray()};
   if (!ctx.out)
   {
      worm_release();
      return NULL;
   }
   int rc = ouro_worm_with_reader(w, mem_reqs_cb, &ctx);
   worm_release();
   if (rc != 0)
   {
      cJSON_Delete(ctx.out);
      return NULL;
   }
   return ctx.out;
}

struct mem_rows_ctx
{
   const char *principal;
   const char *from;
   const char *id_table[256];
   long head;
   cJSON *out;
   cJSON *wanted;
   cJSON *attempts;
};

static int mem_rows_cb(sqlite3 *db, void *opaque)
{
   struct mem_rows_ctx *c = opaque;
   int rows[256] = {0};
   size_t bytes[256] = {0};
   long first = worm_seq_from(db, c->from, c->head);
   if (first < 0)
      return -1;
   sqlite3_stmt *q = NULL;
   if (sqlite3_prepare_v2(db, WORM_HEALTH_ATTEMPTS_SQL, -1, &q, NULL) != SQLITE_OK)
      return -1;
   sqlite3_bind_text(q, 1, c->principal, -1, SQLITE_TRANSIENT);
   sqlite3_bind_int64(q, 2, first);
   sqlite3_bind_int64(q, 3, c->head);
   int rc = SQLITE_ERROR;
   while ((rc = sqlite3_step(q)) == SQLITE_ROW)
   {
      const char *subject = (const char *)sqlite3_column_text(q, 0);
      const char *id = (const char *)sqlite3_column_text(q, 1);
      const cJSON *index = id ? cJSON_GetObjectItemCaseSensitive(c->wanted, id) : NULL;
      if (subject && index && !cJSON_GetObjectItemCaseSensitive(c->attempts, subject))
         cJSON_AddNumberToObject(c->attempts, subject, index->valuedouble);
   }
   sqlite3_finalize(q);
   q = NULL;
   if (rc != SQLITE_DONE)
      return -1;
   if (sqlite3_prepare_v2(db, WORM_HEALTH_ROWS_SQL, -1, &q, NULL) != SQLITE_OK)
      return -1;
   sqlite3_bind_text(q, 1, c->principal, -1, SQLITE_TRANSIENT);
   sqlite3_bind_int64(q, 2, first);
   sqlite3_bind_int64(q, 3, c->head);
   while ((rc = sqlite3_step(q)) == SQLITE_ROW)
   {
      const char *subject = (const char *)sqlite3_column_text(q, 3);
      const cJSON *index = subject ? cJSON_GetObjectItemCaseSensitive(c->attempts, subject) : NULL;
      if (!index)
         continue;
      int i = (int)index->valuedouble;
      if (i < 0 || i >= 256)
         continue;
      const char *id = c->id_table[i];
      cJSON *list = cJSON_GetObjectItemCaseSensitive(c->out, id);
      if (!cJSON_IsArray(list))
         continue;
      bytes[i] += (size_t)sqlite3_column_bytes(q, 4);
      if (++rows[i] > 64 || bytes[i] > 196608)
      {
         cJSON_ReplaceItemInObjectCaseSensitive(c->out, id, cJSON_CreateNull());
         continue;
      }
      cJSON *row = cJSON_CreateObject();
      char seq[32];
      snprintf(seq, sizeof seq, "%lld", (long long)sqlite3_column_int64(q, 0));
      cJSON_AddStringToObject(row, "sequence", seq);
      const char *names[] = {"event_id", "action", "attempt_id", "detail", "row_hash"};
      for (int col = 0; col < 5; col++)
      {
         const char *v = (const char *)sqlite3_column_text(q, col + 1);
         cJSON_AddStringToObject(row, names[col], v ? v : "");
      }
      cJSON_AddItemToArray(list, row);
   }
   sqlite3_finalize(q);
   return rc == SQLITE_DONE ? 0 : -1;
}

cJSON *audit_worm_memory_request_rows(const char *principal, const char *from,
                                      const cJSON *request_ids, long head)
{
   int count = cJSON_GetArraySize(request_ids);
   if (!principal || !*principal || !from || !cJSON_IsArray(request_ids) || count > 256 ||
       head <= 0)
      return NULL;
   ouro_worm_t *w = worm_acquire_rd();
   if (!w)
      return NULL;
   struct mem_rows_ctx ctx = {
       principal,           from, {0}, head, cJSON_CreateObject(), cJSON_CreateObject(),
       cJSON_CreateObject()};
   if (!ctx.out || !ctx.wanted || !ctx.attempts)
      goto fail;
   int i = 0;
   const cJSON *req_item = NULL;
   cJSON_ArrayForEach(req_item, request_ids)
   {
      if (i >= count)
         break;
      const char *id = cJSON_GetStringValue(req_item);
      if (!id || !*id || cJSON_GetObjectItemCaseSensitive(ctx.wanted, id))
         goto fail;
      ctx.id_table[i] = id;
      cJSON_AddNumberToObject(ctx.wanted, id, i);
      cJSON_AddItemToObject(ctx.out, id, cJSON_CreateArray());
      i++;
   }
   if (ouro_worm_with_reader(w, mem_rows_cb, &ctx) != 0)
      goto fail;
   worm_release();
   cJSON_Delete(ctx.wanted);
   cJSON_Delete(ctx.attempts);
   return ctx.out;
fail:
   worm_release();
   cJSON_Delete(ctx.wanted);
   cJSON_Delete(ctx.attempts);
   cJSON_Delete(ctx.out);
   return NULL;
}
