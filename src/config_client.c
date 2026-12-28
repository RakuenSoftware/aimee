/* Native caller contract for the independently running pure-Go config module.
 * This file contains no config parser, schema, defaults, or storage. It only
 * uses the existing generic JSON-over-event-bus call path. */
#include "config_client.h"
#include "module_json_call.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CONFIG_CLIENT_MAX_BODY   (16u * 1024u * 1024u)
#define CONFIG_CLIENT_TIMEOUT_MS 5000

static pthread_rwlock_t g_config_client_lock = PTHREAD_RWLOCK_INITIALIZER;
static cJSON *g_config_client_values;
static char g_config_client_version[65];

/* Announcements (config-changed, ouroboros ring D14). The bus consumer thread
 * records them under their own lock, which is never held across a module call:
 * g_config_client_lock is held across the snapshot call, whose reply that same
 * thread routes, so taking it there would deadlock. */
static pthread_mutex_t g_announce_lock = PTHREAD_MUTEX_INITIALIZER;
static atomic_int g_announcements_used;
static unsigned long g_announced;      /* announcements received */
static unsigned long g_announced_seen; /* g_announced when the snapshot was fetched */
static char g_announced_version[65];   /* "" for a missed announcement */
static _Thread_local char g_config_client_error[160];

/* Narrow transport seam used by contract tests. Production resolves this weak
 * default, which is the existing generic JSON event-bus caller. */
__attribute__((weak)) cJSON *config_client_transport_call(uint32_t event_kind, uint32_t stage_id,
                                                          cJSON *request, size_t max_body,
                                                          int timeout_ms,
                                                          ouro_module_call_result_t *result)
{
   return aimee_module_json_call(event_kind, stage_id, request, max_body, timeout_ms, result);
}

static const char *config_client_result_name(ouro_module_call_result_t result)
{
   switch (result)
   {
   case OURO_MODULE_CALL_CAPABILITY_ABSENT:
      return "config module unavailable";
   case OURO_MODULE_CALL_DEADLINE_EXCEEDED:
      return "config module timeout";
   case OURO_MODULE_CALL_CANCELLED:
      return "config module call cancelled";
   case OURO_MODULE_CALL_INVALID_REQUEST:
      return "config module rejected request";
   case OURO_MODULE_CALL_RESPONSE_TOO_LARGE:
      return "config module response too large";
   default:
      return "config module transport failure";
   }
}

static void config_client_error(const char *message)
{
   snprintf(g_config_client_error, sizeof(g_config_client_error), "%s", message ? message : "");
}

const char *config_client_last_error(void)
{
   return g_config_client_error;
}

int config_client_key_is_secret(const char *key)
{
   return config_client_secret_name(key) != NULL;
}

static const struct
{
   const char *key;
   const char *name;
} config_secrets[] = {{"db2_url", "AIMEE_DB2_URL"},
                      {"search_tavily_api_key", "AIMEE_SEARCH_TAVILY_API_KEY"},
                      {"proxy_token", "AIMEE_PROXY_TOKEN"},
                      {"ingress_trusted_proxy_secret", "AIMEE_INGRESS_PROXY_SECRET"},
                      {"kb_api_bearer_token", "AIMEE_KB_API_BEARER_TOKEN"},
                      {"telemetry_metrics_token", "AIMEE_TELEMETRY_METRICS_TOKEN"},
                      {"kb_client_bearer_token", "AIMEE_KB_CLIENT_BEARER_TOKEN"},
                      {"kb_connection_string", "AIMEE_KB_CONN"},
                      {"kb_service_identity_token", "AIMEE_KB_SERVICE_IDENTITY_TOKEN"},
                      {"server_api_bearer_token", "AIMEE_API_BEARER_TOKEN"},
                      {"trigger_auth_token", "AIMEE_TRIGGER_AUTH_TOKEN"},
                      {"kb_curator_provider_api_key", "AIMEE_KB_CURATOR_PROVIDER_API_KEY"},
                      {"embedder_api_key", "EMBEDDER_API_KEY"},
                      {"synthesis_api_key", "SYNTHESIS_API_KEY"},
                      {"memory_backend_token", "AIMEE_MEMORY_BACKEND_TOKEN"}};

const char *config_client_secret_key(size_t index)
{
   return index < sizeof(config_secrets) / sizeof(config_secrets[0]) ? config_secrets[index].key
                                                                     : NULL;
}

const char *config_client_secret_name(const char *key)
{
   if (!key)
      return NULL;
   for (size_t i = 0; i < sizeof(config_secrets) / sizeof(config_secrets[0]); i++)
      if (!strcmp(key, config_secrets[i].key))
         return config_secrets[i].name;
   return NULL;
}

/* The external config dependency still carries inert pre-retirement defaults.
 * Exclude that namespace from application snapshots and reject writes; keep
 * credential classification above solely for legacy redaction. */
static int config_key_is_retired(const char *key)
{
   return key &&
          (strcmp(key, "db2") == 0 || strncmp(key, "db2_", 4) == 0 || strncmp(key, "db2.", 4) == 0);
}

void config_client_use_announcements(void)
{
   atomic_store(&g_announcements_used, 1);
}

void config_client_note_announcement(const uint8_t *payload, uint32_t len)
{
   char version[65] = {0};
   if (payload && len)
   {
      cJSON *body = cJSON_ParseWithLength((const char *)payload, len);
      cJSON *field = body ? cJSON_GetObjectItemCaseSensitive(body, "version") : NULL;
      if (cJSON_IsString(field) && strlen(field->valuestring) == 64)
         snprintf(version, sizeof version, "%s", field->valuestring);
      cJSON_Delete(body);
   }
   pthread_mutex_lock(&g_announce_lock);
   g_announced++;
   snprintf(g_announced_version, sizeof g_announced_version, "%s", version);
   pthread_mutex_unlock(&g_announce_lock);
}

static unsigned long announced_now(void)
{
   pthread_mutex_lock(&g_announce_lock);
   unsigned long n = g_announced;
   pthread_mutex_unlock(&g_announce_lock);
   return n;
}

static int config_client_fetch_and_swap(void)
{
   /* Perform the bus RPC and JSON filtering completely outside the rwlock so
    * concurrent readers never stall across a refresh round-trip. An announcement
    * arriving while this fetch is in flight is newer than what it returns, so
    * the count is sampled before the call. */
   unsigned long announced = announced_now();
   cJSON *request = cJSON_CreateObject();
   if (!request || !cJSON_AddStringToObject(request, "operation", "snapshot"))
   {
      cJSON_Delete(request);
      config_client_error("cannot allocate config request");
      return -1;
   }
   ouro_module_call_result_t result = OURO_MODULE_CALL_INTERNAL;
   cJSON *response =
       config_client_transport_call(AIMEE_CONFIG_EVENT_KIND, AIMEE_CONFIG_STAGE_ID, request,
                                    CONFIG_CLIENT_MAX_BODY, CONFIG_CLIENT_TIMEOUT_MS, &result);
   if (!response)
   {
      config_client_error(config_client_result_name(result));
      return -1;
   }
   cJSON *ok = cJSON_GetObjectItemCaseSensitive(response, "ok");
   cJSON *values = cJSON_GetObjectItemCaseSensitive(response, "values");
   cJSON *version = cJSON_GetObjectItemCaseSensitive(response, "version");
   if (!cJSON_IsTrue(ok) || !cJSON_IsObject(values))
   {
      cJSON *message = cJSON_GetObjectItemCaseSensitive(response, "error");
      config_client_error(cJSON_IsString(message) ? message->valuestring
                                                  : "malformed config reply");
      cJSON_Delete(response);
      return -1;
   }
   cJSON *copy = cJSON_Duplicate(values, 1);
   char version_copy[65] = {0};
   if (cJSON_IsString(version) && strlen(version->valuestring) == 64)
      snprintf(version_copy, sizeof(version_copy), "%s", version->valuestring);
   cJSON_Delete(response);
   if (!copy)
   {
      config_client_error("cannot retain config reply");
      return -1;
   }
   cJSON *field = copy->child;
   while (field)
   {
      cJSON *next = field->next;
      if (config_key_is_retired(field->string))
         cJSON_Delete(cJSON_DetachItemViaPointer(copy, field));
      field = next;
   }
   pthread_rwlock_wrlock(&g_config_client_lock);
   cJSON *old = g_config_client_values;
   g_config_client_values = copy;
   snprintf(g_config_client_version, sizeof(g_config_client_version), "%s", version_copy);
   pthread_rwlock_unlock(&g_config_client_lock);
   cJSON_Delete(old);
   pthread_mutex_lock(&g_announce_lock);
   if (announced > g_announced_seen)
      g_announced_seen = announced;
   pthread_mutex_unlock(&g_announce_lock);
   config_client_error("");
   return 0;
}

int config_client_changed(void)
{
   if (atomic_load(&g_announcements_used))
   {
      /* The module says when it changes, so asking is unnecessary: changed if
       * anything was announced since the snapshot, unless what was announced is
       * the version already held (this process's own write, echoed back). */
      pthread_rwlock_rdlock(&g_config_client_lock);
      int have = g_config_client_values != NULL;
      char held[65];
      snprintf(held, sizeof held, "%s", g_config_client_version);
      pthread_rwlock_unlock(&g_config_client_lock);
      pthread_mutex_lock(&g_announce_lock);
      int changed = !have || (g_announced != g_announced_seen &&
                              (!g_announced_version[0] || strcmp(g_announced_version, held) != 0));
      if (have && !changed)
         g_announced_seen = g_announced; /* an echo: nothing to refresh */
      pthread_mutex_unlock(&g_announce_lock);
      return changed;
   }
   cJSON *request = cJSON_CreateObject();
   if (!request || !cJSON_AddStringToObject(request, "operation", "version"))
   {
      cJSON_Delete(request);
      return -1;
   }
   ouro_module_call_result_t result = OURO_MODULE_CALL_INTERNAL;
   cJSON *response =
       config_client_transport_call(AIMEE_CONFIG_EVENT_KIND, AIMEE_CONFIG_STAGE_ID, request,
                                    CONFIG_CLIENT_MAX_BODY, CONFIG_CLIENT_TIMEOUT_MS, &result);
   if (!response)
   {
      config_client_error(config_client_result_name(result));
      return -1;
   }
   cJSON *ok = cJSON_GetObjectItemCaseSensitive(response, "ok");
   cJSON *version = cJSON_GetObjectItemCaseSensitive(response, "version");
   if (!cJSON_IsTrue(ok) || !cJSON_IsString(version) || strlen(version->valuestring) != 64)
   {
      cJSON_Delete(response);
      config_client_error("malformed config version reply");
      return -1;
   }
   pthread_rwlock_rdlock(&g_config_client_lock);
   int changed = !g_config_client_values || !g_config_client_version[0] ||
                 strcmp(g_config_client_version, version->valuestring) != 0;
   pthread_rwlock_unlock(&g_config_client_lock);
   cJSON_Delete(response);
   config_client_error("");
   return changed;
}

int config_client_refresh(void)
{
   return config_client_fetch_and_swap();
}

static int config_client_no_cache(void)
{
   const char *no_cache = getenv("AIMEE_NO_CACHE");
   return no_cache && no_cache[0] && strcmp(no_cache, "0") != 0;
}

/* Acquire g_config_client_lock for reading with a populated snapshot. Fetches
 * outside the lock on cache miss or AIMEE_NO_CACHE. Returns 0 with rdlock held,
 * or -1 unlocked on error. */
static int config_client_rdlock_ready(void)
{
   int bypass = config_client_no_cache();
   if (!bypass)
   {
      pthread_rwlock_rdlock(&g_config_client_lock);
      if (g_config_client_values)
         return 0;
      pthread_rwlock_unlock(&g_config_client_lock);
   }
   if (config_client_fetch_and_swap() != 0)
      return -1;
   pthread_rwlock_rdlock(&g_config_client_lock);
   if (!g_config_client_values)
   {
      pthread_rwlock_unlock(&g_config_client_lock);
      return -1;
   }
   return 0;
}

int config_client_read_number(const char *key, double *out)
{
   if (!key || !out)
      return -1;
   if (config_client_rdlock_ready() != 0)
      return -1;
   int rc = 0;
   cJSON *value = cJSON_GetObjectItemCaseSensitive(g_config_client_values, key);
   if (cJSON_IsBool(value))
      *out = cJSON_IsTrue(value) ? 1.0 : 0.0;
   else if (cJSON_IsNumber(value))
      *out = value->valuedouble;
   else
      rc = -1;
   pthread_rwlock_unlock(&g_config_client_lock);
   return rc;
}

int config_client_read_string(const char *key, char *out, size_t n)
{
   if (!key || !out || n == 0)
      return -1;
   out[0] = 0;
   if (config_client_rdlock_ready() != 0)
      return -1;
   int rc = 0;
   cJSON *value = cJSON_GetObjectItemCaseSensitive(g_config_client_values, key);
   if (cJSON_IsString(value))
      snprintf(out, n, "%s", value->valuestring);
   else
      rc = -1;
   pthread_rwlock_unlock(&g_config_client_lock);
   return rc;
}

static cJSON *config_client_indexed_locked(const char *key, int index, const char *member)
{
   cJSON *array = cJSON_GetObjectItemCaseSensitive(g_config_client_values, key);
   cJSON *value = cJSON_IsArray(array) && index >= 0 ? cJSON_GetArrayItem(array, index) : NULL;
   if (member && cJSON_IsObject(value))
      value = cJSON_GetObjectItemCaseSensitive(value, member);
   return value;
}

int config_client_read_indexed_string(const char *key, int index, const char *member, char *out,
                                      size_t n)
{
   if (!key || !out || n == 0)
      return -1;
   out[0] = 0;
   if (config_client_rdlock_ready() != 0)
      return -1;
   int rc = 0;
   cJSON *value = config_client_indexed_locked(key, index, member);
   if (cJSON_IsString(value))
      snprintf(out, n, "%s", value->valuestring);
   else
      rc = -1;
   pthread_rwlock_unlock(&g_config_client_lock);
   return rc;
}

cJSON *config_client_value_copy(const char *key)
{
   if (!key)
      return NULL;
   if (config_client_rdlock_ready() != 0)
      return NULL;
   cJSON *value = cJSON_GetObjectItemCaseSensitive(g_config_client_values, key);
   cJSON *copy = value ? cJSON_Duplicate(value, 1) : NULL;
   pthread_rwlock_unlock(&g_config_client_lock);
   return copy;
}

cJSON *config_client_indexed_value_copy(const char *key, int index)
{
   if (!key || index < 0)
      return NULL;
   if (config_client_rdlock_ready() != 0)
      return NULL;
   cJSON *value = config_client_indexed_locked(key, index, NULL);
   cJSON *copy = value ? cJSON_Duplicate(value, 1) : NULL;
   pthread_rwlock_unlock(&g_config_client_lock);
   return copy;
}

cJSON *config_client_snapshot_copy(void)
{
   if (config_client_rdlock_ready() != 0)
      return NULL;
   cJSON *copy = cJSON_Duplicate(g_config_client_values, 1);
   pthread_rwlock_unlock(&g_config_client_lock);
   return copy;
}

int config_client_set_value(const char *key, cJSON *value)
{
   if (!key || !value || config_key_is_retired(key))
   {
      cJSON_Delete(value);
      return -1;
   }
   cJSON *request = cJSON_CreateObject();
   if (!request || !cJSON_AddStringToObject(request, "operation", "set-versioned") ||
       !cJSON_AddStringToObject(request, "key", key))
   {
      cJSON_Delete(request);
      cJSON_Delete(value);
      return -1;
   }
   cJSON_AddItemToObject(request, "value", value);
   ouro_module_call_result_t result = OURO_MODULE_CALL_INTERNAL;
   cJSON *response =
       config_client_transport_call(AIMEE_CONFIG_EVENT_KIND, AIMEE_CONFIG_STAGE_ID, request,
                                    CONFIG_CLIENT_MAX_BODY, CONFIG_CLIENT_TIMEOUT_MS, &result);
   if (!response)
   {
      config_client_error(config_client_result_name(result));
      return -1;
   }
   int rc = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(response, "ok")) ? 0 : -1;
   if (rc != 0)
   {
      cJSON *message = cJSON_GetObjectItemCaseSensitive(response, "error");
      config_client_error(cJSON_IsString(message) ? message->valuestring
                                                  : "config mutation failed");
   }
   cJSON_Delete(response);
   if (rc == 0)
      rc = config_client_refresh();
   return rc;
}

int config_client_set_number(const char *key, double value)
{
   return config_client_set_value(key, cJSON_CreateNumber(value));
}

int config_client_set_string(const char *key, const char *value)
{
   return config_client_set_value(key, cJSON_CreateString(value ? value : ""));
}

cJSON *config_client_operation_response(const char *operation, cJSON *value)
{
   if (!operation || !operation[0])
   {
      cJSON_Delete(value);
      config_client_error("invalid config operation");
      return NULL;
   }
   cJSON *request = cJSON_CreateObject();
   if (!request || !cJSON_AddStringToObject(request, "operation", operation))
   {
      cJSON_Delete(request);
      cJSON_Delete(value);
      config_client_error("cannot allocate config request");
      return NULL;
   }
   if (value)
      cJSON_AddItemToObject(request, "value", value);
   ouro_module_call_result_t result = OURO_MODULE_CALL_INTERNAL;
   cJSON *response =
       config_client_transport_call(AIMEE_CONFIG_EVENT_KIND, AIMEE_CONFIG_STAGE_ID, request,
                                    CONFIG_CLIENT_MAX_BODY, CONFIG_CLIENT_TIMEOUT_MS, &result);
   if (!response)
   {
      config_client_error(config_client_result_name(result));
      return NULL;
   }
   return response;
}

int config_client_operation(const char *operation, cJSON *value)
{
   cJSON *response = config_client_operation_response(operation, value);
   if (!response)
      return -1;
   int rc = 0;
   if (!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(response, "ok")))
   {
      cJSON *code = cJSON_GetObjectItemCaseSensitive(response, "code");
      cJSON *message = cJSON_GetObjectItemCaseSensitive(response, "error");
      config_client_error(cJSON_IsString(message) ? message->valuestring
                                                  : "config mutation failed");
      if (cJSON_IsString(code) &&
          (!strcmp(code->valuestring, "exists") || !strcmp(code->valuestring, "not_found")))
         rc = -2;
      else if (cJSON_IsString(code) && !strcmp(code->valuestring, "full"))
         rc = -3;
      else
         rc = -1;
   }
   cJSON_Delete(response);
   if (rc == 0 || rc == -2)
      if (config_client_refresh() != 0)
         return -1;
   return rc;
}
