/* workspace_manifest.c — parse aimee.workspace.yaml into workspace_manifest_t.
 *
 * Supported manifest shape (block YAML only):
 *
 *   id: billing-service             # optional stable single-project identity
 *
 *   repos:
 *     - id: billing-api             # optional stable per-repository identity
 *       url: https://github.com/example/repo.git
 *       path: ./repos/repo        # optional clone destination
 *
 *   dependencies:
 *     c:
 *       apt:
 *         - libssl-dev
 *         - cmake
 *     python:
 *       pip:
 *         - requests
 *         - flask
 *     js:
 *       npm:
 *         - install               # bare "install" → npm install
 *
 *   secrets:
 *     - name: GITHUB_TOKEN
 *       description: PAT for private repos
 *
 *   quickstart:
 *     index: true
 *     generate_rules: true
 */

#include <stdio.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "workspace_manifest.h"
#include <aimee/workspace/module_api.h>
#include "headers/yaml.h"
#include "vendor/headers/cJSON.h"

/* ------------------------------------------------------------------ */
/* Helpers                                                             */
/* ------------------------------------------------------------------ */

/* Read the entire file at path into a malloc'd NUL-terminated buffer.
 * Returns NULL on error. Caller frees. */
static char *read_file(const char *path)
{
   FILE *fp = fopen(path, "r");
   if (!fp)
      return NULL;
   if (fseek(fp, 0, SEEK_END) != 0)
   {
      fclose(fp);
      return NULL;
   }
   long len = ftell(fp);
   rewind(fp);
   if (len < 0)
   {
      fclose(fp);
      return NULL;
   }
   char *buf = malloc((size_t)len + 1);
   if (!buf)
   {
      fclose(fp);
      return NULL;
   }
   size_t nread = fread(buf, 1, (size_t)len, fp);
   fclose(fp);
   buf[nread] = '\0';
   return buf;
}

/* Append pkg to a space-separated command being built in buf[buflen]. */
static void append_pkg(char *buf, size_t buflen, const char *pkg)
{
   size_t cur = strlen(buf);
   if (cur > 0 && cur + 1 < buflen)
   {
      buf[cur++] = ' ';
      buf[cur] = '\0';
   }
   size_t plen = strlen(pkg);
   if (cur + plen < buflen)
   {
      memcpy(buf + cur, pkg, plen + 1);
   }
}

static int manifest_stable_id_ok(const char *id)
{
   if (!id || !id[0] || strlen(id) >= 128)
      return 0;
   for (const unsigned char *p = (const unsigned char *)id; *p; p++)
      if (!(isalnum(*p) || *p == '.' || *p == '_' || *p == ':' || *p == '/' || *p == '@' ||
            *p == '+' || *p == '-'))
         return 0;
   return 1;
}

/* ------------------------------------------------------------------ */
/* Dependency section parser                                           */
/* ------------------------------------------------------------------ */

/* Build install command(s) from a single language object, e.g.:
 *   c:
 *     apt:
 *       - libssl-dev
 * lang_obj is the value under the language key (an object of pkg-mgr → list).
 */
static void parse_lang_deps(const cJSON *lang_obj, workspace_manifest_t *out)
{
   if (!cJSON_IsObject(lang_obj))
      return;

   const cJSON *pm_item = NULL;
   cJSON_ArrayForEach(pm_item, lang_obj)
   {
      if (!pm_item->string)
         continue;
      const char *pm = pm_item->string; /* e.g. "apt", "pip", "npm", "cargo" */

      /* Build the prefix for this package manager */
      char prefix[128] = "";
      if (strcmp(pm, "apt") == 0 || strcmp(pm, "apt-get") == 0)
         snprintf(prefix, sizeof(prefix), "apt-get install -y");
      else if (strcmp(pm, "pip") == 0 || strcmp(pm, "pip3") == 0)
         snprintf(prefix, sizeof(prefix), "pip install");
      else if (strcmp(pm, "npm") == 0)
         snprintf(prefix, sizeof(prefix), "npm install");
      else if (strcmp(pm, "cargo") == 0)
         snprintf(prefix, sizeof(prefix), "cargo add");
      else if (strcmp(pm, "brew") == 0)
         snprintf(prefix, sizeof(prefix), "brew install");
      else
         snprintf(prefix, sizeof(prefix), "%s install", pm);

      /* Collect packages from the array */
      char cmd[512];
      snprintf(cmd, sizeof(cmd), "%s", prefix);

      int has_pkg = 0;
      if (cJSON_IsArray(pm_item))
      {
         const cJSON *pkg = NULL;
         cJSON_ArrayForEach(pkg, pm_item)
         {
            if (!cJSON_IsString(pkg))
               continue;
            const char *pname = pkg->valuestring;
            /* npm: bare "install" means just "npm install" with no extra pkg */
            if (strcmp(pm, "npm") == 0 && strcmp(pname, "install") == 0)
               continue;
            append_pkg(cmd, sizeof(cmd), pname);
            has_pkg = 1;
         }
      }

      /* npm with no explicit packages → "npm install" is sufficient on its own */
      if (strcmp(pm, "npm") == 0 && !has_pkg)
      {
         snprintf(cmd, sizeof(cmd), "npm install");
         has_pkg = 1;
      }

      /* Only record if we have something to run */
      if ((has_pkg || strlen(cmd) > strlen(prefix)) && out->dep_cmd_count < MANIFEST_MAX_DEP_CMDS)
      {
         snprintf(out->dep_cmds[out->dep_cmd_count++].cmd, sizeof(out->dep_cmds[0].cmd), "%s", cmd);
      }
   }
}

static workspace_manifest_parse_provider_fn g_manifest_parse_provider = NULL;

void workspace_manifest_register_parse_provider(workspace_manifest_parse_provider_fn fn)
{
   g_manifest_parse_provider = fn;
}

/* Parse via the Go workspace module stage 4 when available.
 * Returns  0 on valid parsed manifest,
 *         -2 when the module definitively rejected the manifest,
 *         -1 when the provider is unavailable or transport failed (fallback). */
static int workspace_manifest_parse_via_provider(const char *raw_yaml, workspace_manifest_t *out)
{
   if (!g_manifest_parse_provider || !raw_yaml || !out)
      return -1;

   cJSON *req = cJSON_CreateObject();
   if (!req)
      return -1;
   cJSON_AddNumberToObject(req, "version", 1);
   cJSON_AddStringToObject(req, "yaml", raw_yaml);
   char *req_str = cJSON_PrintUnformatted(req);
   cJSON_Delete(req);
   if (!req_str)
      return -1;

   char *resp_str = NULL;
   int rc = g_manifest_parse_provider(req_str, &resp_str);
   free(req_str);
   if (rc != 0 || !resp_str)
   {
      free(resp_str);
      return -1;
   }

   cJSON *resp = cJSON_Parse(resp_str);
   free(resp_str);
   if (!cJSON_IsObject(resp))
   {
      cJSON_Delete(resp);
      return -1;
   }
   const cJSON *valid = cJSON_GetObjectItemCaseSensitive(resp, "valid");
   if (!cJSON_IsBool(valid))
   {
      cJSON_Delete(resp);
      return -1;
   }
   if (!cJSON_IsTrue(valid))
   {
      cJSON_Delete(resp);
      return -2;
   }

   memset(out, 0, sizeof(*out));
   out->index = 1;
   out->generate_rules = 1;

   const cJSON *id = cJSON_GetObjectItemCaseSensitive(resp, "id");
   if (cJSON_IsString(id) && id->valuestring[0])
      snprintf(out->id, sizeof(out->id), "%s", id->valuestring);

   const cJSON *repos = cJSON_GetObjectItemCaseSensitive(resp, "repos");
   if (cJSON_IsArray(repos))
   {
      const cJSON *entry = NULL;
      cJSON_ArrayForEach(entry, repos)
      {
         if (out->repo_count >= MANIFEST_MAX_REPOS)
            break;
         if (!cJSON_IsObject(entry))
            continue;
         const cJSON *url_item = cJSON_GetObjectItemCaseSensitive(entry, "url");
         if (!cJSON_IsString(url_item) || !url_item->valuestring[0])
            continue;
         manifest_repo_t *r = &out->repos[out->repo_count++];
         snprintf(r->url, sizeof(r->url), "%s", url_item->valuestring);
         const cJSON *rid = cJSON_GetObjectItemCaseSensitive(entry, "id");
         if (cJSON_IsString(rid) && rid->valuestring[0])
            snprintf(r->id, sizeof(r->id), "%s", rid->valuestring);
         const cJSON *rpath = cJSON_GetObjectItemCaseSensitive(entry, "path");
         if (cJSON_IsString(rpath) && rpath->valuestring[0])
            snprintf(r->path, sizeof(r->path), "%s", rpath->valuestring);
      }
   }

   const cJSON *deps = cJSON_GetObjectItemCaseSensitive(resp, "dep_cmds");
   if (cJSON_IsArray(deps))
   {
      const cJSON *cmd = NULL;
      cJSON_ArrayForEach(cmd, deps)
      {
         if (out->dep_cmd_count >= MANIFEST_MAX_DEP_CMDS)
            break;
         if (cJSON_IsString(cmd) && cmd->valuestring[0])
            snprintf(out->dep_cmds[out->dep_cmd_count++].cmd, sizeof(out->dep_cmds[0].cmd), "%s",
                     cmd->valuestring);
      }
   }

   const cJSON *secrets = cJSON_GetObjectItemCaseSensitive(resp, "secrets");
   if (cJSON_IsArray(secrets))
   {
      const cJSON *entry = NULL;
      cJSON_ArrayForEach(entry, secrets)
      {
         if (out->secret_count >= MANIFEST_MAX_SECRETS)
            break;
         if (!cJSON_IsObject(entry))
            continue;
         const cJSON *name_item = cJSON_GetObjectItemCaseSensitive(entry, "name");
         if (!cJSON_IsString(name_item) || !name_item->valuestring[0])
            continue;
         manifest_secret_t *s = &out->secrets[out->secret_count++];
         snprintf(s->name, sizeof(s->name), "%s", name_item->valuestring);
         const cJSON *desc_item = cJSON_GetObjectItemCaseSensitive(entry, "description");
         if (cJSON_IsString(desc_item) && desc_item->valuestring[0])
            snprintf(s->description, sizeof(s->description), "%s", desc_item->valuestring);
      }
   }

   const cJSON *idx = cJSON_GetObjectItemCaseSensitive(resp, "index");
   if (cJSON_IsBool(idx))
      out->index = cJSON_IsTrue(idx) ? 1 : 0;
   const cJSON *gr = cJSON_GetObjectItemCaseSensitive(resp, "generate_rules");
   if (cJSON_IsBool(gr))
      out->generate_rules = cJSON_IsTrue(gr) ? 1 : 0;

   cJSON_Delete(resp);
   return 0;
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

int workspace_manifest_load(const char *dir_or_path, workspace_manifest_t *out)
{
   if (!dir_or_path || !out)
      return -1;

   /* Resolve the file path */
   char path[MAX_PATH_LEN];
   struct stat st;
   if (stat(dir_or_path, &st) == 0 && S_ISDIR(st.st_mode))
      snprintf(path, sizeof(path), "%s/%s", dir_or_path, WORKSPACE_MANIFEST_FILENAME);
   else
      snprintf(path, sizeof(path), "%s", dir_or_path);

   if (access(path, F_OK) != 0)
      return -1;

   char *buf = read_file(path);
   if (!buf)
      return -1;

   int mod_rc = workspace_manifest_parse_via_provider(buf, out);
   if (mod_rc == 0 || mod_rc == -2)
   {
      free(buf);
      return mod_rc;
   }

   cJSON *root = yaml_parse(buf);
   free(buf);
   if (!root)
      return -2;

   memset(out, 0, sizeof(*out));
   /* Defaults */
   out->index = 1;
   out->generate_rules = 1;

   const cJSON *manifest_id = cJSON_GetObjectItemCaseSensitive(root, "id");
   if (manifest_id)
   {
      if (!cJSON_IsString(manifest_id) || !manifest_id->valuestring[0] ||
          !manifest_stable_id_ok(manifest_id->valuestring))
      {
         cJSON_Delete(root);
         return -2;
      }
      snprintf(out->id, sizeof(out->id), "%s", manifest_id->valuestring);
   }

   /* --- repos --- */
   const cJSON *repos = cJSON_GetObjectItemCaseSensitive(root, "repos");
   if (cJSON_IsArray(repos))
   {
      const cJSON *entry = NULL;
      cJSON_ArrayForEach(entry, repos)
      {
         if (out->repo_count >= MANIFEST_MAX_REPOS)
            break;
         if (!cJSON_IsObject(entry))
            continue;

         const cJSON *id_item = cJSON_GetObjectItemCaseSensitive(entry, "id");
         if (id_item && (!cJSON_IsString(id_item) || !id_item->valuestring[0] ||
                         !manifest_stable_id_ok(id_item->valuestring)))
         {
            cJSON_Delete(root);
            return -2;
         }
         const cJSON *url_item = cJSON_GetObjectItemCaseSensitive(entry, "url");
         if (!cJSON_IsString(url_item) || !url_item->valuestring[0])
         {
            /* Once an entry declares an identity, malformed repository
             * structure is authoritative failure, not a skippable hint. */
            if (id_item)
            {
               cJSON_Delete(root);
               return -2;
            }
            continue;
         }

         manifest_repo_t *r = &out->repos[out->repo_count++];
         snprintf(r->url, sizeof(r->url), "%s", url_item->valuestring);

         if (id_item)
            snprintf(r->id, sizeof(r->id), "%s", id_item->valuestring);

         const cJSON *path_item = cJSON_GetObjectItemCaseSensitive(entry, "path");
         if (cJSON_IsString(path_item) && path_item->valuestring[0])
            snprintf(r->path, sizeof(r->path), "%s", path_item->valuestring);
      }
   }

   /* An explicit identity is authority, not a hint. Reject invalid or
    * duplicate declarations rather than silently falling through to a remote
    * or path-derived identity and merging two repositories later. */
   if (out->id[0] && !manifest_stable_id_ok(out->id))
   {
      cJSON_Delete(root);
      return -2;
   }
   for (int i = 0; i < out->repo_count; i++)
   {
      if (out->repos[i].id[0] && !manifest_stable_id_ok(out->repos[i].id))
      {
         cJSON_Delete(root);
         return -2;
      }
      for (int j = i + 1; out->repos[i].id[0] && j < out->repo_count; j++)
         if (strcmp(out->repos[i].id, out->repos[j].id) == 0)
         {
            cJSON_Delete(root);
            return -2;
         }
      if (out->id[0] && out->repos[i].id[0] && strcmp(out->id, out->repos[i].id) == 0)
      {
         cJSON_Delete(root);
         return -2;
      }
   }

   /* --- dependencies --- */
   const cJSON *deps = cJSON_GetObjectItemCaseSensitive(root, "dependencies");
   if (cJSON_IsObject(deps))
   {
      const cJSON *lang_item = NULL;
      cJSON_ArrayForEach(lang_item, deps) parse_lang_deps(lang_item, out);
   }

   /* --- secrets --- */
   const cJSON *secrets = cJSON_GetObjectItemCaseSensitive(root, "secrets");
   if (cJSON_IsArray(secrets))
   {
      const cJSON *entry = NULL;
      cJSON_ArrayForEach(entry, secrets)
      {
         if (out->secret_count >= MANIFEST_MAX_SECRETS)
            break;
         if (!cJSON_IsObject(entry))
            continue;

         const cJSON *name_item = cJSON_GetObjectItemCaseSensitive(entry, "name");
         if (!cJSON_IsString(name_item) || !name_item->valuestring[0])
            continue;

         manifest_secret_t *s = &out->secrets[out->secret_count++];
         snprintf(s->name, sizeof(s->name), "%s", name_item->valuestring);

         const cJSON *desc_item = cJSON_GetObjectItemCaseSensitive(entry, "description");
         if (cJSON_IsString(desc_item) && desc_item->valuestring[0])
            snprintf(s->description, sizeof(s->description), "%s", desc_item->valuestring);
      }
   }

   /* --- quickstart --- */
   const cJSON *qs = cJSON_GetObjectItemCaseSensitive(root, "quickstart");
   if (cJSON_IsObject(qs))
   {
      const cJSON *idx = cJSON_GetObjectItemCaseSensitive(qs, "index");
      if (cJSON_IsBool(idx))
         out->index = cJSON_IsTrue(idx) ? 1 : 0;

      const cJSON *gr = cJSON_GetObjectItemCaseSensitive(qs, "generate_rules");
      if (cJSON_IsBool(gr))
         out->generate_rules = cJSON_IsTrue(gr) ? 1 : 0;
   }

   cJSON_Delete(root);
   return 0;
}
