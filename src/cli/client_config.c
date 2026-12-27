#include "client_config.h"

#include "cli_client.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#if !defined(_WIN32) && !defined(_WIN64)
#include <sys/stat.h>
#include <unistd.h>
#endif

static cJSON *(*g_provider)(const char *key);
static cJSON *(*g_operation_provider)(const char *operation, const cJSON *value);
static int g_cache_enabled;

/* Core is shared with daemon/test binaries that do not link the thin-client
 * dispatcher. Weak declarations keep the dependency one-way while the real
 * CLI resolves them normally. */
#if defined(__GNUC__)
extern cJSON *cli_v1_dispatch(cJSON *req, int timeout_ms) __attribute__((weak));
extern char *cli_v1_client_endpoint(void) __attribute__((weak));
extern const char *aimee_home(void) __attribute__((weak));
#endif

void client_config_set_cache_enabled(int enabled)
{
   g_cache_enabled = enabled ? 1 : 0;
}

#if !defined(_WIN32) && !defined(_WIN64)
#define CLIENT_CONFIG_CACHE_TTL_SECS 300

static int client_cache_ttl_secs(void)
{
   return g_cache_enabled ? CLIENT_CONFIG_CACHE_TTL_SECS : 0;
}

static void client_cache_path(const char *prefix, char *out, size_t cap)
{
   out[0] = '\0';
   const char *home = NULL;
#if defined(__GNUC__)
   if (aimee_home)
      home = aimee_home();
#endif
   if (!home || !home[0])
      return;
   char *ep = NULL;
#if defined(__GNUC__)
   if (cli_v1_client_endpoint)
      ep = cli_v1_client_endpoint();
#endif
   const char *key = (ep && ep[0]) ? ep : "local";
   uint64_t h = 1469598103934665603ULL;
   for (const char *q = key; *q; q++)
   {
      h ^= (unsigned char)*q;
      h *= 1099511628211ULL;
   }
   free(ep);
   if ((size_t)snprintf(out, cap, "%s/%s-%016llx.json", home, prefix, (unsigned long long)h) >= cap)
      out[0] = '\0';
}

static cJSON *client_cache_read(const char *prefix, int ttl_secs)
{
   if (ttl_secs <= 0)
      return NULL;
   char path[1024];
   client_cache_path(prefix, path, sizeof(path));
   if (!path[0])
      return NULL;
   struct stat st;
   if (stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 || st.st_size > (1 << 20))
      return NULL;
   time_t now = time(NULL);
   if (now < st.st_mtime || (now - st.st_mtime) > (time_t)ttl_secs)
      return NULL;
   FILE *f = fopen(path, "r");
   if (!f)
      return NULL;
   char *buf = malloc((size_t)st.st_size + 1);
   if (!buf)
   {
      fclose(f);
      return NULL;
   }
   size_t got = fread(buf, 1, (size_t)st.st_size, f);
   fclose(f);
   buf[got] = '\0';
   cJSON *doc = cJSON_Parse(buf);
   free(buf);
   return doc;
}

static void client_cache_write(const char *prefix, const cJSON *doc)
{
   if (!doc)
      return;
   char path[1024];
   client_cache_path(prefix, path, sizeof(path));
   if (!path[0])
      return;
   char *text = cJSON_PrintUnformatted(doc);
   if (!text)
      return;
   char tmp[1056];
   snprintf(tmp, sizeof(tmp), "%s.tmp.%d", path, (int)getpid());
   FILE *f = fopen(tmp, "w");
   if (f)
   {
      fputs(text, f);
      fclose(f);
      (void)chmod(tmp, 0600);
      if (rename(tmp, path) != 0)
         (void)unlink(tmp);
   }
   free(text);
}

static void client_cache_invalidate(const char *prefix)
{
   char path[1024];
   client_cache_path(prefix, path, sizeof(path));
   if (path[0])
      (void)unlink(path);
}
#endif

void client_config_invalidate_cache(void)
{
#if !defined(_WIN32) && !defined(_WIN64)
   client_cache_invalidate("cli-config-cache");
#endif
}

void client_config_invalidate_workspaces_cache(void)
{
#if !defined(_WIN32) && !defined(_WIN64)
   client_cache_invalidate("cli-workspaces-cache");
#endif
}

void client_config_invalidate_for_method(const char *method)
{
   if (!method)
      return;
   if (strcmp(method, "workspace.add") == 0 || strcmp(method, "workspace.remove") == 0)
      client_config_invalidate_workspaces_cache();
   else if (strcmp(method, "config.set") == 0)
      client_config_invalidate_cache();
}

void client_config_set_provider(cJSON *(*provider)(const char *key))
{
   g_provider = provider;
}

void client_config_set_operation_provider(cJSON *(*provider)(const char *operation,
                                                             const cJSON *value))
{
   g_operation_provider = provider;
}

static cJSON *client_config_operation_response(const char *operation, cJSON *value)
{
   if (!operation || !operation[0])
   {
      cJSON_Delete(value);
      return NULL;
   }
   if (g_operation_provider)
   {
      cJSON *response = g_operation_provider(operation, value);
      cJSON_Delete(value);
      return response;
   }
#if defined(__GNUC__)
   if (!cli_v1_dispatch)
   {
      cJSON_Delete(value);
      return NULL;
   }
#endif
   cJSON *request = cJSON_CreateObject();
   if (!request)
   {
      cJSON_Delete(value);
      return NULL;
   }
   cJSON_AddStringToObject(request, "method", "config.set");
   cJSON_AddStringToObject(request, "operation", operation);
   if (value)
      cJSON_AddItemToObject(request, "value", value);
   cJSON *response = cli_v1_dispatch(request, 5000);
   cJSON_Delete(request);
#if !defined(_WIN32) && !defined(_WIN64)
   client_cache_invalidate("cli-config-cache");
#endif
   return response;
}

int client_config_operation(const char *operation, cJSON *value)
{
   cJSON *response = client_config_operation_response(operation, value);
   cJSON *status = cJSON_GetObjectItemCaseSensitive(response, "status");
   int rc = cJSON_IsObject(response) &&
                    (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(response, "ok")) ||
                     (cJSON_IsString(status) && !strcmp(status->valuestring, "ok")))
                ? 0
                : -1;
   cJSON_Delete(response);
   return rc;
}

int client_config_profile_present(const char *name)
{
   cJSON *value = cJSON_CreateObject();
   if (!value || !cJSON_AddStringToObject(value, "name", name ? name : ""))
   {
      cJSON_Delete(value);
      return -1;
   }
   cJSON *response = client_config_operation_response("profile-present", value);
   cJSON *present = cJSON_GetObjectItemCaseSensitive(response, "present");
   int rc = cJSON_IsBool(present) ? cJSON_IsTrue(present) : -1;
   cJSON_Delete(response);
   return rc;
}

cJSON *client_config_profile_list(void)
{
   cJSON *response = client_config_operation_response("profile-list", NULL);
   cJSON *profiles = cJSON_GetObjectItemCaseSensitive(response, "profiles");
   cJSON *copy = cJSON_IsArray(profiles) ? cJSON_Duplicate(profiles, 1) : NULL;
   cJSON_Delete(response);
   return copy;
}

cJSON *client_config_value(const char *key)
{
   if (!key || !key[0])
      return NULL;
   if (g_provider)
      return g_provider(key);
#if defined(__GNUC__)
   if (!cli_v1_dispatch)
      return NULL;
#endif
#if !defined(_WIN32) && !defined(_WIN64)
   int ttl = client_cache_ttl_secs();
   cJSON *cached_map = client_cache_read("cli-config-cache", ttl);
   if (cJSON_IsObject(cached_map))
   {
      cJSON *hit = cJSON_GetObjectItemCaseSensitive(cached_map, key);
      if (hit)
      {
         cJSON *dup = cJSON_IsNull(hit) ? NULL : cJSON_Duplicate(hit, 1);
         cJSON_Delete(cached_map);
         return dup;
      }
   }
#endif
   cJSON *request = cJSON_CreateObject();
   if (!request)
   {
#if !defined(_WIN32) && !defined(_WIN64)
      cJSON_Delete(cached_map);
#endif
      return NULL;
   }
   cJSON_AddStringToObject(request, "method", "config.get");
   cJSON_AddStringToObject(request, "key", key);
   cJSON *response = cli_v1_dispatch(request, 5000);
   cJSON_Delete(request);
   if (!cJSON_IsObject(response))
   {
#if !defined(_WIN32) && !defined(_WIN64)
      cJSON_Delete(cached_map);
#endif
      cJSON_Delete(response);
      return NULL;
   }
   cJSON *value = cJSON_GetObjectItemCaseSensitive(response, "value");
   if (!value)
   {
      cJSON *config = cJSON_GetObjectItemCaseSensitive(response, "config");
      value = cJSON_IsObject(config) ? cJSON_GetObjectItemCaseSensitive(config, key) : NULL;
   }
   cJSON *copy = value ? cJSON_Duplicate(value, 1) : NULL;
#if !defined(_WIN32) && !defined(_WIN64)
   if (ttl > 0)
   {
      if (!cJSON_IsObject(cached_map))
      {
         cJSON_Delete(cached_map);
         cached_map = cJSON_CreateObject();
      }
      if (cached_map)
      {
         cJSON_DeleteItemFromObjectCaseSensitive(cached_map, key);
         cJSON_AddItemToObject(cached_map, key,
                               copy ? cJSON_Duplicate(copy, 1) : cJSON_CreateNull());
         client_cache_write("cli-config-cache", cached_map);
      }
   }
   cJSON_Delete(cached_map);
#endif
   cJSON_Delete(response);
   return copy;
}

int client_config_bool(const char *key, int fallback)
{
   cJSON *value = client_config_value(key);
   int result = cJSON_IsBool(value) ? cJSON_IsTrue(value) : fallback;
   cJSON_Delete(value);
   return result;
}

int client_config_int(const char *key, int fallback)
{
   cJSON *value = client_config_value(key);
   int result = cJSON_IsNumber(value) ? value->valueint : fallback;
   cJSON_Delete(value);
   return result;
}

int client_config_string(const char *key, char *out, unsigned long out_size, const char *fallback)
{
   if (!out || out_size == 0)
      return -1;
   cJSON *value = client_config_value(key);
   const char *text = cJSON_IsString(value) ? value->valuestring : fallback;
   snprintf(out, (size_t)out_size, "%s", text ? text : "");
   int found = cJSON_IsString(value);
   cJSON_Delete(value);
   return found;
}

/* Hooks are installed globally, but their policy belongs only to registered
 * workspaces. An unavailable registry is distinct from an empty registry. */
int client_config_workspace_contains(const char *cwd)
{
   cJSON *rows = NULL;
   if (g_provider)
      rows = g_provider("workspaces");
   else
   {
#if defined(__GNUC__)
      if (!cli_v1_dispatch)
         return -1;
#endif
#if !defined(_WIN32) && !defined(_WIN64)
      int ttl = client_cache_ttl_secs();
      cJSON *cached_ws = client_cache_read("cli-workspaces-cache", ttl);
      if (cJSON_IsArray(cached_ws))
         rows = cached_ws;
      else
         cJSON_Delete(cached_ws);
#endif
      if (!rows)
      {
         cJSON *req = cJSON_CreateObject();
         cJSON_AddStringToObject(req, "method", "workspace.list");
         cJSON *resp = cli_v1_dispatch(req, 5000);
         cJSON_Delete(req);
         rows = cJSON_Duplicate(cJSON_GetObjectItemCaseSensitive(resp, "workspaces"), 1);
         cJSON_Delete(resp);
#if !defined(_WIN32) && !defined(_WIN64)
         if (ttl > 0 && cJSON_IsArray(rows))
            client_cache_write("cli-workspaces-cache", rows);
#endif
      }
   }
   if (!cJSON_IsArray(rows))
   {
      cJSON_Delete(rows);
      return -1;
   }
   int found = 0;
   const cJSON *row;
   cJSON_ArrayForEach(row, rows)
   {
      const char *root = cJSON_IsString(row)
                             ? row->valuestring
                             : cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(row, "path"));
      if (!root || !root[0] || !cwd)
         continue;
      size_t n = strlen(root);
      while (n > 1 && root[n - 1] == '/')
         n--;
      if (strncmp(root, cwd, n) == 0 && (n == 1 || cwd[n] == '/' || cwd[n] == '\0'))
      {
         found = 1;
         break;
      }
   }
   cJSON_Delete(rows);
   return found;
}
