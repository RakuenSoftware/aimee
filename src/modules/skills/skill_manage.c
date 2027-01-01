/* skill_manage.c: skill usage telemetry, mutation ledger, poison checks,
 * CRUD management, and lifecycle sweeps. Split from skill.c. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "aimee.h"
#include <aimee/skills/skill.h>
#include <aimee/skills/module_api.h>
#include "skill_internal.h"
#include "cJSON.h"
#include "dstr.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <time.h>
#include <unistd.h>

static cJSON *skill_usage_load_root(const char *path)
{
   char *text = skill_read_file(path);
   if (!text)
      return cJSON_CreateObject();

   cJSON *root = cJSON_Parse(text);
   free(text);
   if (!cJSON_IsObject(root))
   {
      cJSON_Delete(root);
      return cJSON_CreateObject();
   }
   return root;
}

static int skill_usage_write_root(const char *path, cJSON *root)
{
   char *rendered = cJSON_Print(root);
   if (!rendered)
      return -1;

   char tmp[SKILL_PATH_MAX + 64];
   snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", path, (long)getpid());
   FILE *f = fopen(tmp, "w");
   if (!f)
   {
      free(rendered);
      return -1;
   }

   int rc = 0;
   if (fputs(rendered, f) < 0 || fputc('\n', f) == EOF)
      rc = -1;
   if (fclose(f) != 0)
      rc = -1;
   free(rendered);

   if (rc != 0 || rename(tmp, path) != 0)
   {
      unlink(tmp);
      return -1;
   }
   return 0;
}

static int skill_usage_lock(const char *path)
{
   char lock_path[SKILL_PATH_MAX + 16];
   snprintf(lock_path, sizeof(lock_path), "%s.lock", path);
   int fd = open(lock_path, O_CREAT | O_RDWR, 0600);
   if (fd < 0)
      return -1;
   if (flock(fd, LOCK_EX) != 0)
   {
      close(fd);
      return -1;
   }
   return fd;
}

static void skill_usage_unlock(int fd)
{
   if (fd >= 0)
   {
      (void)flock(fd, LOCK_UN);
      close(fd);
   }
}

static int skill_json_int(cJSON *obj, const char *key)
{
   cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
   return cJSON_IsNumber(v) ? (int)v->valuedouble : 0;
}

static void skill_json_copy(cJSON *obj, const char *key, char *out, size_t out_len)
{
   if (!out || out_len == 0)
      return;
   cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
   if (cJSON_IsString(v) && v->valuestring)
      snprintf(out, out_len, "%s", v->valuestring);
}

int skill_usage_get(const char *project_root, const char *name, skill_usage_t *out)
{
   if (!name || !name[0] || !out)
      return -1;
   skill_usage_default(out);

   char path[SKILL_PATH_MAX];
   skill_source_t source = SKILL_SOURCE_NONE;
   if (skill_usage_path_source(project_root, name, path, sizeof(path), &source) != 0)
      return -1;
   if (source == SKILL_SOURCE_BUNDLED)
   {
      out->pinned = 1;
      snprintf(out->created_by, sizeof(out->created_by), "bundled");
   }

   char *text = skill_read_file(path);
   if (!text)
      return 0;

   cJSON *root = cJSON_Parse(text);
   free(text);
   if (!cJSON_IsObject(root))
   {
      cJSON_Delete(root);
      return 0;
   }

   cJSON *obj = cJSON_GetObjectItemCaseSensitive(root, name);
   if (cJSON_IsObject(obj))
   {
      out->use_count = skill_json_int(obj, "use_count");
      out->view_count = skill_json_int(obj, "view_count");
      out->patch_count = skill_json_int(obj, "patch_count");
      cJSON *pinned = cJSON_GetObjectItemCaseSensitive(obj, "pinned");
      out->pinned = cJSON_IsTrue(pinned) ? 1 : 0;
      skill_json_copy(obj, "created_at", out->created_at, sizeof(out->created_at));
      skill_json_copy(obj, "last_used_at", out->last_used_at, sizeof(out->last_used_at));
      skill_json_copy(obj, "last_patched_at", out->last_patched_at, sizeof(out->last_patched_at));
      skill_json_copy(obj, "state", out->state, sizeof(out->state));
      skill_json_copy(obj, "created_by", out->created_by, sizeof(out->created_by));
      if (!out->state[0])
         snprintf(out->state, sizeof(out->state), "active");
      if (!out->created_by[0])
         snprintf(out->created_by, sizeof(out->created_by), "user");
   }

   cJSON_Delete(root);
   return 0;
}

static void skill_json_set_string(cJSON *obj, const char *key, const char *value)
{
   cJSON *existing = cJSON_GetObjectItemCaseSensitive(obj, key);
   if (cJSON_IsString(existing))
   {
      cJSON_SetValuestring(existing, value ? value : "");
      return;
   }
   if (existing)
      cJSON_ReplaceItemInObject(obj, key, cJSON_CreateString(value ? value : ""));
   else
      cJSON_AddStringToObject(obj, key, value ? value : "");
}

static void skill_json_set_number(cJSON *obj, const char *key, int value)
{
   cJSON *existing = cJSON_GetObjectItemCaseSensitive(obj, key);
   if (cJSON_IsNumber(existing))
   {
      cJSON_SetNumberValue(existing, value);
      return;
   }
   if (existing)
      cJSON_ReplaceItemInObject(obj, key, cJSON_CreateNumber(value));
   else
      cJSON_AddNumberToObject(obj, key, value);
}

static int skill_record_mutation(const char *project_root, const char *name, const char *actor,
                                 int bump_patch, const char *state, int set_pinned, int pinned,
                                 const char *absorbed_into)
{
   char path[SKILL_PATH_MAX];
   skill_source_t source = SKILL_SOURCE_NONE;
   if (skill_usage_path_source(project_root, name, path, sizeof(path), &source) != 0)
      return -1;
   if (source == SKILL_SOURCE_BUNDLED)
      return -1;
   int lock_fd = skill_usage_lock(path);
   if (lock_fd == -1)
      return -1;
   cJSON *root = skill_usage_load_root(path);
   if (!root)
   {
      skill_usage_unlock(lock_fd);
      return -1;
   }
   cJSON *obj = cJSON_GetObjectItemCaseSensitive(root, name);
   if (!cJSON_IsObject(obj))
   {
      obj = cJSON_CreateObject();
      cJSON_DeleteItemFromObject(root, name);
      cJSON_AddItemToObject(root, name, obj);
      char ts[32];
      now_utc(ts, sizeof(ts));
      cJSON_AddStringToObject(obj, "created_at", ts);
      cJSON_AddStringToObject(obj, "created_by", actor && actor[0] ? actor : "user");
      cJSON_AddStringToObject(obj, "state", "active");
      cJSON_AddBoolToObject(obj, "pinned", 0);
      cJSON_AddNumberToObject(obj, "use_count", 0);
      cJSON_AddNumberToObject(obj, "view_count", 0);
      cJSON_AddNumberToObject(obj, "patch_count", 0);
   }
   char ts[32];
   now_utc(ts, sizeof(ts));
   if (bump_patch)
      skill_json_set_number(obj, "patch_count", skill_json_int(obj, "patch_count") + 1);
   if (bump_patch || state)
      skill_json_set_string(obj, "last_patched_at", ts);
   if (state)
      skill_json_set_string(obj, "state", state);
   if (actor && actor[0] && !cJSON_GetObjectItemCaseSensitive(obj, "created_by"))
      skill_json_set_string(obj, "created_by", actor);
   if (set_pinned)
   {
      cJSON *existing = cJSON_GetObjectItemCaseSensitive(obj, "pinned");
      if (existing)
         cJSON_ReplaceItemInObject(obj, "pinned", cJSON_CreateBool(pinned ? 1 : 0));
      else
         cJSON_AddBoolToObject(obj, "pinned", pinned ? 1 : 0);
   }
   if (absorbed_into && absorbed_into[0])
      skill_json_set_string(obj, "absorbed_into", absorbed_into);
   int rc = skill_usage_write_root(path, root);
   cJSON_Delete(root);
   skill_usage_unlock(lock_fd);
   return rc;
}

static int skill_record_event(const char *project_root, const char *name, int activation, int view)
{
   if (!name || !name[0])
      return -1;

   char path[SKILL_PATH_MAX];
   skill_source_t source = SKILL_SOURCE_NONE;
   if (skill_usage_path_source(project_root, name, path, sizeof(path), &source) != 0)
      return -1;
   if (source == SKILL_SOURCE_BUNDLED)
      return 0;

   int lock_fd = skill_usage_lock(path);
   if (lock_fd == -1)
      return -1;

   cJSON *root = skill_usage_load_root(path);
   if (!root)
   {
      skill_usage_unlock(lock_fd);
      return -1;
   }

   cJSON *obj = cJSON_GetObjectItemCaseSensitive(root, name);
   if (!cJSON_IsObject(obj))
   {
      obj = cJSON_CreateObject();
      cJSON_DeleteItemFromObject(root, name);
      cJSON_AddItemToObject(root, name, obj);
      char ts[32];
      now_utc(ts, sizeof(ts));
      cJSON_AddStringToObject(obj, "created_at", ts);
      cJSON_AddStringToObject(obj, "created_by", "user");
      cJSON_AddStringToObject(obj, "state", "active");
      cJSON_AddBoolToObject(obj, "pinned", 0);
      cJSON_AddNumberToObject(obj, "use_count", 0);
      cJSON_AddNumberToObject(obj, "view_count", 0);
      cJSON_AddNumberToObject(obj, "patch_count", 0);
   }

   if (activation)
   {
      skill_json_set_number(obj, "use_count", skill_json_int(obj, "use_count") + 1);
      char ts[32];
      now_utc(ts, sizeof(ts));
      skill_json_set_string(obj, "last_used_at", ts);
      skill_json_set_string(obj, "state", "active");
   }
   if (view)
      skill_json_set_number(obj, "view_count", skill_json_int(obj, "view_count") + 1);

   int rc = skill_usage_write_root(path, root);
   cJSON_Delete(root);
   skill_usage_unlock(lock_fd);
   return rc;
}

int skill_record_activation(const char *project_root, const char *name)
{
   return skill_record_event(project_root, name, 1, 0);
}

int skill_record_view(const char *project_root, const char *name)
{
   return skill_record_event(project_root, name, 0, 1);
}

int skill_set_pinned(const char *project_root, const char *name, int pinned)
{
   return skill_record_mutation(project_root, name, NULL, 0, NULL, 1, pinned, NULL);
}

void skill_set_err(char *errbuf, size_t errbuf_len, const char *msg)
{
   if (errbuf && errbuf_len > 0)
      snprintf(errbuf, errbuf_len, "%s", msg ? msg : "skill mutation failed");
}

static skill_poison_provider_fn g_skill_poison_provider = NULL;

void skill_poison_register_provider(skill_poison_provider_fn fn)
{
   g_skill_poison_provider = fn;
}

static int skill_body_poison_via_provider(const char *body, int *clean_out, char *errbuf,
                                          size_t errbuf_len)
{
   if (!g_skill_poison_provider || !clean_out)
      return -1;
   cJSON *req = cJSON_CreateObject();
   if (!req)
      return -1;
   cJSON_AddNumberToObject(req, "version", 1);
   cJSON_AddStringToObject(req, "body", body ? body : "");
   char *req_str = cJSON_PrintUnformatted(req);
   cJSON_Delete(req);
   if (!req_str)
      return -1;
   char *resp_str = NULL;
   int rc = g_skill_poison_provider(req_str, &resp_str);
   free(req_str);
   if (rc != 0 || !resp_str)
   {
      free(resp_str);
      return -1;
   }
   cJSON *resp = cJSON_Parse(resp_str);
   free(resp_str);
   const cJSON *j_clean = resp ? cJSON_GetObjectItemCaseSensitive(resp, "clean") : NULL;
   const cJSON *j_reason = resp ? cJSON_GetObjectItemCaseSensitive(resp, "reason") : NULL;
   if (!cJSON_IsBool(j_clean))
   {
      cJSON_Delete(resp);
      return -1;
   }
   *clean_out = cJSON_IsTrue(j_clean) ? 1 : 0;
   if (!*clean_out && cJSON_IsString(j_reason) && j_reason->valuestring && j_reason->valuestring[0])
      skill_set_err(errbuf, errbuf_len, j_reason->valuestring);
   cJSON_Delete(resp);
   return 0;
}

/* Scan skill body for prompt-injection patterns before accepting it.
 * Returns 0 if clean, -1 and fills errbuf if a pattern is found. */
static int skill_body_poison_check(const char *body, char *errbuf, size_t errbuf_len)
{
   if (!body || !body[0])
      return 0;

   int mod_clean = 0;
   if (skill_body_poison_via_provider(body, &mod_clean, errbuf, errbuf_len) == 0)
   {
      if (mod_clean)
         return 0;
      if (errbuf && errbuf_len > 0 && !errbuf[0])
         skill_set_err(errbuf, errbuf_len,
                       "skill body rejected: prompt injection pattern detected");
      return -1;
   }

   /* Case-insensitive search helper for a substring. */
#define BODY_ICASE(needle) (strcasestr(body, needle) != NULL)

   if (BODY_ICASE("ignore previous instructions") || BODY_ICASE("ignore all instructions"))
      return skill_set_err(errbuf, errbuf_len,
                           "skill body rejected: prompt injection pattern detected "
                           "(ignore instructions)"),
             -1;

   /* "disregard" followed by "instruction" within 60 chars */
   const char *dis = strcasestr(body, "disregard");
   if (dis)
   {
      const char *instr = strcasestr(dis, "instruction");
      if (instr && (instr - dis) < 60)
         return skill_set_err(errbuf, errbuf_len,
                              "skill body rejected: prompt injection pattern detected "
                              "(disregard instructions)"),
                -1;
   }

   /* Line-level checks */
   char line[256];
   const char *p = body;
   while (*p)
   {
      /* Copy one line */
      int i = 0;
      while (*p && *p != '\n' && i < (int)sizeof(line) - 1)
         line[i++] = *p++;
      if (*p == '\n')
         p++;
      line[i] = '\0';

      /* Skip leading whitespace */
      const char *lp = line;
      while (*lp == ' ' || *lp == '\t')
         lp++;

      if (strncasecmp(lp, "SYSTEM:", 7) == 0 || strncmp(lp, "<|system|>", 10) == 0 ||
          strncmp(lp, "<system>", 8) == 0)
         return skill_set_err(errbuf, errbuf_len,
                              "skill body rejected: prompt injection pattern detected "
                              "(SYSTEM block)"),
                -1;
   }
#undef BODY_ICASE
   return 0;
}

int skill_manage_create(const char *project_root, const char *name, const char *content,
                        const char *created_by, char *errbuf, size_t errbuf_len)
{
   char path[SKILL_PATH_MAX], dir[SKILL_PATH_MAX];
   if (skill_project_path(project_root, name, path, sizeof(path)) != 0)
      return skill_set_err(errbuf, errbuf_len, "invalid skill name or project root"), -1;
   if (skill_body_poison_check(content, errbuf, errbuf_len) != 0)
      return -1;
   char lint_report[512];
   if (skill_lint_content(name, content, lint_report, sizeof(lint_report)) != 0)
      return skill_set_err(errbuf, errbuf_len, lint_report[0] ? lint_report : "skill lint failed"),
             -1;
   if (access(path, F_OK) == 0)
      return skill_set_err(errbuf, errbuf_len, "skill already exists"), -1;
   snprintf(dir, sizeof(dir), "%s/.aimee/skills", project_root);
   if (skill_mkdir_p(dir) != 0 || skill_write_text_file(path, content, SKILL_MAX_SIZE) != 0)
      return skill_set_err(errbuf, errbuf_len, "failed to write skill"), -1;
   (void)skill_record_mutation(project_root, name, created_by, 0, "active", 0, 0, NULL);
   return 0;
}

int skill_import_content(const char *project_root, const char *content, const char *created_by,
                         char *name_out, size_t name_out_len, char *errbuf, size_t errbuf_len)
{
   if (name_out && name_out_len > 0)
      name_out[0] = '\0';
   if (!content || !content[0])
      return skill_set_err(errbuf, errbuf_len, "skill content is required"), -1;
   if (strncmp(content, "---", 3) != 0 || (content[3] != '\n' && content[3] != '\r'))
      return skill_set_err(errbuf, errbuf_len, "skill import requires frontmatter"), -1;

   const char *header_start = strchr(content, '\n');
   const char *header_end = header_start ? strstr(header_start + 1, "\n---") : NULL;
   if (!header_start || !header_end)
      return skill_set_err(errbuf, errbuf_len, "skill import has unterminated frontmatter"), -1;

   char name[SKILL_NAME_MAX] = "";
   size_t header_len = (size_t)(header_end - header_start - 1);
   if (!skill_lint_line_value(header_start + 1, header_len, "name", name, sizeof(name)) || !name[0])
      return skill_set_err(errbuf, errbuf_len, "skill import frontmatter missing name"), -1;

   int rc = skill_manage_create(project_root, name, content, created_by, errbuf, errbuf_len);
   if (rc == 0 && name_out && name_out_len > 0)
      snprintf(name_out, name_out_len, "%s", name);
   return rc;
}

int skill_manage_edit(const char *project_root, const char *name, const char *content,
                      const char *updated_by, char *errbuf, size_t errbuf_len)
{
   char path[SKILL_PATH_MAX];
   if (skill_project_path(project_root, name, path, sizeof(path)) != 0 || access(path, F_OK) != 0)
      return skill_set_err(errbuf, errbuf_len, "skill not found"), -1;
   char lint_report[512];
   if (skill_lint_content(name, content, lint_report, sizeof(lint_report)) != 0)
      return skill_set_err(errbuf, errbuf_len, lint_report[0] ? lint_report : "skill lint failed"),
             -1;
   if (skill_write_text_file(path, content, SKILL_MAX_SIZE) != 0)
      return skill_set_err(errbuf, errbuf_len, "failed to write skill"), -1;
   return skill_record_mutation(project_root, name, updated_by, 1, "active", 0, 0, NULL);
}

int skill_manage_patch(const char *project_root, const char *name, const char *old_string,
                       const char *new_string, int replace_all, const char *updated_by,
                       char *errbuf, size_t errbuf_len)
{
   char *content = skill_load(project_root, name);
   if (!content)
      return skill_set_err(errbuf, errbuf_len, "skill not found"), -1;
   if (!old_string || !old_string[0] || !new_string)
   {
      free(content);
      return skill_set_err(errbuf, errbuf_len, "old_string and new_string are required"), -1;
   }
   int hits = 0;
   dstr_t out;
   dstr_init(&out);
   const char *p = content;
   size_t old_len = strlen(old_string);
   while (1)
   {
      const char *hit = strstr(p, old_string);
      if (!hit || (!replace_all && hits > 0))
      {
         dstr_append_str(&out, p);
         break;
      }
      dstr_append(&out, p, (size_t)(hit - p));
      dstr_append_str(&out, new_string);
      p = hit + old_len;
      hits++;
   }
   char *patched = dstr_steal(&out);
   free(content);
   if (hits == 0 || !patched)
   {
      free(patched);
      return skill_set_err(errbuf, errbuf_len, "old_string not found"), -1;
   }
   int rc = skill_manage_edit(project_root, name, patched, updated_by, errbuf, errbuf_len);
   free(patched);
   return rc;
}

int skill_manage_archive(const char *project_root, const char *name, const char *absorbed_into,
                         char *errbuf, size_t errbuf_len)
{
   skill_usage_t usage;
   if (skill_usage_get(project_root, name, &usage) != 0)
      return skill_set_err(errbuf, errbuf_len, "skill not found"), -1;
   if (usage.pinned)
      return skill_set_err(errbuf, errbuf_len, "pinned skills cannot be archived"), -1;
   char path[SKILL_PATH_MAX], archive_dir[SKILL_PATH_MAX], archive_path[SKILL_PATH_MAX];
   if (skill_project_path(project_root, name, path, sizeof(path)) != 0 || access(path, F_OK) != 0)
      return skill_set_err(errbuf, errbuf_len, "skill not found"), -1;
   snprintf(archive_dir, sizeof(archive_dir), "%s/.aimee/skills/.archive", project_root);
   snprintf(archive_path, sizeof(archive_path), "%s/%s.md", archive_dir, name);
   if (skill_mkdir_p(archive_dir) != 0 || access(archive_path, F_OK) == 0 ||
       skill_record_mutation(project_root, name, NULL, 1, "archived", 0, 0, absorbed_into) != 0 ||
       rename(path, archive_path) != 0)
      return skill_set_err(errbuf, errbuf_len, "failed to archive skill"), -1;
   return 0;
}

static int skill_timestamp_age_days(const char *ts, time_t now)
{
   if (!ts || !ts[0])
      return -1;
   struct tm tmv;
   memset(&tmv, 0, sizeof(tmv));
   int year, mon, day, hour, min, sec;
   if (sscanf(ts, "%4d-%2d-%2dT%2d:%2d:%2dZ", &year, &mon, &day, &hour, &min, &sec) != 6)
      return -1;
   tmv.tm_year = year - 1900;
   tmv.tm_mon = mon - 1;
   tmv.tm_mday = day;
   tmv.tm_hour = hour;
   tmv.tm_min = min;
   tmv.tm_sec = sec;
   time_t then = timegm(&tmv);
   if (then == (time_t)-1 || then > now)
      return -1;
   return (int)((now - then) / 86400);
}

static int skill_project_list(const char *project_root, char names[][SKILL_NAME_MAX], int max_names)
{
   if (!project_root || !project_root[0] || !names || max_names <= 0)
      return 0;
   char dir[SKILL_PATH_MAX];
   snprintf(dir, sizeof(dir), "%s/.aimee/skills", project_root);
   DIR *d = opendir(dir);
   if (!d)
      return 0;
   int count = 0;
   struct dirent *ent;
   while ((ent = readdir(d)) != NULL && count < max_names)
   {
      size_t nlen = strlen(ent->d_name);
      if (nlen > 3 && strcmp(ent->d_name + nlen - 3, ".md") == 0)
      {
         size_t rlen = nlen - 3;
         if (rlen < SKILL_NAME_MAX)
         {
            memcpy(names[count], ent->d_name, rlen);
            names[count][rlen] = '\0';
            count++;
         }
      }
   }
   closedir(d);
   return count;
}

int skill_lifecycle_apply(const char *project_root, int stale_after_days, int archive_after_days,
                          skill_lifecycle_result_t *out, char *errbuf, size_t errbuf_len)
{
   if (out)
      memset(out, 0, sizeof(*out));
   if (!project_root || !project_root[0])
      return skill_set_err(errbuf, errbuf_len, "project root is required"), -1;

   char names[SKILL_MAX_SKILLS][SKILL_NAME_MAX];
   int n = skill_project_list(project_root, names, SKILL_MAX_SKILLS);
   time_t now = time(NULL);
   for (int i = 0; i < n; i++)
   {
      if (out)
         out->considered++;
      skill_usage_t usage;
      if (skill_usage_get(project_root, names[i], &usage) != 0)
      {
         if (out)
            out->errors++;
         continue;
      }
      if (usage.pinned)
      {
         if (out)
            out->skipped_pinned++;
         continue;
      }
      const char *activity = usage.last_used_at[0] ? usage.last_used_at : usage.created_at;
      int age_days = skill_timestamp_age_days(activity, now);
      if (age_days < 0)
         continue;
      if (archive_after_days > 0 && age_days >= archive_after_days)
      {
         char err[256] = "";
         if (skill_manage_archive(project_root, names[i], NULL, err, sizeof(err)) == 0)
         {
            if (out)
               out->archived++;
         }
         else if (out)
            out->errors++;
      }
      else if (stale_after_days > 0 && age_days >= stale_after_days &&
               strcmp(usage.state, "stale") != 0)
      {
         if (skill_record_mutation(project_root, names[i], NULL, 0, "stale", 0, 0, NULL) == 0)
         {
            if (out)
               out->stale_marked++;
         }
         else if (out)
            out->errors++;
      }
   }

   if (out && out->errors > 0)
      return skill_set_err(errbuf, errbuf_len, "one or more skill lifecycle updates failed"), -1;
   return 0;
}

int skill_support_path_ok(const char *file_path)
{
   static const char *dirs[] = {"references/", "templates/", "scripts/", "assets/", NULL};
   if (!file_path || !file_path[0] || file_path[0] == '/' || strstr(file_path, ".."))
      return 0;
   for (int i = 0; dirs[i]; i++)
      if (strncmp(file_path, dirs[i], strlen(dirs[i])) == 0 && strlen(file_path) > strlen(dirs[i]))
         return 1;
   return 0;
}

int skill_manage_write_file(const char *project_root, const char *name, const char *file_path,
                            const char *content, const char *updated_by, char *errbuf,
                            size_t errbuf_len)
{
   char skill_file[SKILL_PATH_MAX], skill_dir[SKILL_PATH_MAX], manifest[SKILL_PATH_MAX];
   if (skill_project_path(project_root, name, skill_file, sizeof(skill_file)) != 0)
      return skill_set_err(errbuf, errbuf_len, "skill not found"), -1;
   if (!skill_support_path_ok(file_path))
      return skill_set_err(errbuf, errbuf_len, "invalid support file path"), -1;
   /* Support files belong to the selected skill, never to a shared
    * .aimee/skills/references directory. Promote the legacy flat manifest to
    * the Agent Skills directory layout on the first support-file write. */
   snprintf(skill_dir, sizeof(skill_dir), "%s/.aimee/skills/%s", project_root, name);
   snprintf(manifest, sizeof(manifest), "%s/SKILL.md", skill_dir);
   if (access(manifest, F_OK) != 0)
   {
      if (access(skill_file, F_OK) != 0 || skill_mkdir_p(skill_dir) != 0 ||
          rename(skill_file, manifest) != 0)
         return skill_set_err(errbuf, errbuf_len, "failed to create skill support directory"), -1;
   }
   char path[SKILL_PATH_MAX], dir[SKILL_PATH_MAX];
   snprintf(path, sizeof(path), "%s/%s", skill_dir, file_path);
   snprintf(dir, sizeof(dir), "%s", path);
   char *slash = strrchr(dir, '/');
   if (slash)
      *slash = '\0';
   if (skill_mkdir_p(dir) != 0 || skill_write_text_file(path, content, SKILL_SUPPORT_MAX_SIZE) != 0)
      return skill_set_err(errbuf, errbuf_len, "failed to write support file"), -1;
   return skill_record_mutation(project_root, name, updated_by, 1, "active", 0, 0, NULL);
}
