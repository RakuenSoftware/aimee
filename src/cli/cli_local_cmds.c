/* cli_local_cmds.c: local-only CLI subcommands (clean, session brief,
 * claude-proxy) split from cli_main.c. */
#include "cli_local_cmds.h"

#include "aimee_home.h"
#include "cJSON.h"
#include "client_constants.h"
#include "client_integrations.h"
#include "platform.h"
#include "platform_path.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* --- aimee clean [--force] --- */

/* Remove aimee hooks and MCP entries from a JSON settings file. */
static int clean_settings_file(const char *path)
{
   FILE *fp = fopen(path, "r");
   if (!fp)
      return 0;
   fseek(fp, 0, SEEK_END);
   long sz = ftell(fp);
   fseek(fp, 0, SEEK_SET);
   if (sz <= 0 || sz >= (1L << 20))
   {
      fclose(fp);
      return 0;
   }
   char *buf = malloc((size_t)sz + 1);
   if (!buf)
   {
      fclose(fp);
      return -1;
   }
   size_t n = fread(buf, 1, (size_t)sz, fp);
   fclose(fp);
   buf[n] = '\0';

   cJSON *root = cJSON_Parse(buf);
   free(buf);
   if (!root)
      return 0;

   int changed = 0;

   /* Remove aimee entries from all hook events */
   cJSON *hooks = cJSON_GetObjectItemCaseSensitive(root, "hooks");
   if (hooks && cJSON_IsObject(hooks))
   {
      cJSON *event = NULL;
      cJSON_ArrayForEach(event, hooks)
      {
         if (!cJSON_IsArray(event))
            continue;
         for (int i = cJSON_GetArraySize(event) - 1; i >= 0; i--)
         {
            cJSON *entry = cJSON_GetArrayItem(event, i);
            cJSON *hlist = cJSON_GetObjectItemCaseSensitive(entry, "hooks");
            if (!hlist || !cJSON_IsArray(hlist))
               continue;
            cJSON *h = NULL;
            cJSON_ArrayForEach(h, hlist)
            {
               cJSON *c = cJSON_GetObjectItemCaseSensitive(h, "command");
               if (c && cJSON_IsString(c) && strstr(c->valuestring, "aimee"))
               {
                  cJSON_DeleteItemFromArray(event, i);
                  changed = 1;
                  break;
               }
            }
         }
      }
   }

   /* Remove aimee MCP server */
   cJSON *mcp = cJSON_GetObjectItemCaseSensitive(root, "mcpServers");
   if (mcp && cJSON_HasObjectItem(mcp, "aimee"))
   {
      cJSON_DeleteItemFromObjectCaseSensitive(mcp, "aimee");
      changed = 1;
   }

   if (changed)
   {
      char *out = cJSON_Print(root);
      cJSON_Delete(root);
      if (!out)
         return -1;
      fp = fopen(path, "w");
      if (!fp)
      {
         free(out);
         return -1;
      }
      fputs(out, fp);
      fputc('\n', fp);
      fclose(fp);
      free(out);
      fprintf(stderr, "  cleaned %s\n", path);
   }
   else
   {
      cJSON_Delete(root);
   }
   return 0;
}

int cli_clean(int argc, char **argv)
{
   int force = 0;
   for (int i = 0; i < argc; i++)
   {
      if (strcmp(argv[i], "--force") == 0)
         force = 1;
   }

   /* Two paths in play here:
    *   `base` = aimee config root (profile-aware via aimee_home())
    *   `home` = real $HOME — for paths to OTHER tools' settings
    *            (claude/gemini/codex/copilot) which legitimately
    *            ignore aimee's profile system. */
   const char *base = aimee_home();
   if (!base)
      base = "/tmp/.config/aimee";
   const char *home = platform_home_dir();
   if (!home)
      home = "/tmp";

   char config_dir[MAX_PATH_LEN];
   snprintf(config_dir, sizeof(config_dir), "%s", base);

   if (!force)
   {
      fprintf(stderr,
              "This will remove all aimee data:\n"
              "  %s/          (config, state, keys, logs)\n\n"
              "And clean aimee hooks/MCP entries from:\n"
              "  ~/.claude/settings.json\n"
              "  ~/.gemini/settings.json\n"
              "  ~/.codex/hooks.json, ~/.codex/mcp-config.json\n"
              "  ~/.copilot/config.json, ~/.copilot/mcp-config.json\n\n"
              "Run with --force to proceed.\n",
              config_dir);
      return 0;
   }

   fprintf(stderr, "Cleaning aimee installation...\n");

   /* Remove aimee config directory */
   char cmd[MAX_PATH_LEN + 32];
   snprintf(cmd, sizeof(cmd), "rm -rf '%s'", config_dir);
   (void)system(cmd);
   fprintf(stderr, "  removed %s\n", config_dir);

   /* Clean hooks and MCP entries from tool settings files */
   static const char *settings_files[] = {
       ".claude/settings.json",  ".gemini/settings.json", ".codex/hooks.json",
       ".codex/mcp-config.json", ".copilot/config.json",  ".copilot/mcp-config.json",
   };
   char path[MAX_PATH_LEN];
   for (size_t i = 0; i < sizeof(settings_files) / sizeof(settings_files[0]); i++)
   {
      if (snprintf(path, sizeof(path), "%s/%s", home, settings_files[i]) >= (int)sizeof(path))
         continue;
      clean_settings_file(path);
   }

   fprintf(stderr, "Done. Run the installer to set up fresh.\n");
   return 0;
}

static int client_session_brief_is_file(const char *name)
{
   if (!name || strncmp(name, "session-", 8) != 0)
      return 0;
   const char *suffix = strstr(name, ".brief.md");
   return suffix && suffix[9] == '\0' && suffix > name + 8;
}

static int client_session_brief_list(const char *config_dir)
{
   DIR *d = opendir(config_dir);
   if (!d)
   {
      fprintf(stderr, "No session briefs found.\n");
      return 1;
   }

   struct dirent *ent;
   int count = 0;
   while ((ent = readdir(d)) != NULL)
   {
      if (!client_session_brief_is_file(ent->d_name))
         continue;
      const char *suffix = strstr(ent->d_name, ".brief.md");
      char sid[128];
      size_t id_len = (size_t)(suffix - (ent->d_name + 8));
      if (id_len == 0 || id_len >= sizeof(sid))
         continue;
      memcpy(sid, ent->d_name + 8, id_len);
      sid[id_len] = '\0';

      char path[MAX_PATH_LEN];
      snprintf(path, sizeof(path), "%s/%s", config_dir, ent->d_name);
      struct stat st;
      if (stat(path, &st) != 0)
         continue;

      struct tm tm_buf;
      gmtime_r(&st.st_mtime, &tm_buf);
      char ts[24];
      strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M UTC", &tm_buf);
      printf("%s  %s  %ld bytes\n", sid, ts, (long)st.st_size);
      count++;
   }
   closedir(d);
   if (count == 0)
   {
      fprintf(stderr, "No session briefs found.\n");
      return 1;
   }
   return 0;
}

static char *client_session_brief_latest_sid(const char *config_dir)
{
   DIR *d = opendir(config_dir);
   if (!d)
      return NULL;

   char best_sid[128] = "";
   time_t best_mtime = 0;
   struct dirent *ent;
   while ((ent = readdir(d)) != NULL)
   {
      if (!client_session_brief_is_file(ent->d_name))
         continue;

      char path[MAX_PATH_LEN];
      snprintf(path, sizeof(path), "%s/%s", config_dir, ent->d_name);
      struct stat st;
      if (stat(path, &st) != 0 || st.st_mtime <= best_mtime)
         continue;

      const char *suffix = strstr(ent->d_name, ".brief.md");
      size_t id_len = (size_t)(suffix - (ent->d_name + 8));
      if (id_len == 0 || id_len >= sizeof(best_sid))
         continue;
      memcpy(best_sid, ent->d_name + 8, id_len);
      best_sid[id_len] = '\0';
      best_mtime = st.st_mtime;
   }
   closedir(d);
   return best_sid[0] ? strdup(best_sid) : NULL;
}

static char *client_session_brief_sid_from_cwd(const char *config_dir)
{
   char cwd[MAX_PATH_LEN];
   const char *marker = NULL;
   if (!getcwd(cwd, sizeof(cwd)) || !(marker = strstr(cwd, "/.aimee/worktrees/")))
      return NULL;
   const char *start = marker + strlen("/.aimee/worktrees/");
   const char *end = strchr(start, '/');
   size_t len = end ? (size_t)(end - start) : strlen(start);
   char prefix[128];
   if (len < 8 || len >= sizeof(prefix))
      return NULL;
   memcpy(prefix, start, len);
   prefix[len] = '\0';
   DIR *d = opendir(config_dir);
   if (!d)
      return strdup(prefix);
   char best_sid[128] = "";
   time_t best_mtime = 0;
   size_t prefix_len = strlen(prefix);
   struct dirent *ent;
   while ((ent = readdir(d)) != NULL)
   {
      if (!client_session_brief_is_file(ent->d_name))
         continue;

      const char *suffix = strstr(ent->d_name, ".brief.md");
      char sid[128];
      size_t id_len = (size_t)(suffix - (ent->d_name + 8));
      if (id_len == 0 || id_len >= sizeof(sid))
         continue;
      memcpy(sid, ent->d_name + 8, id_len);
      sid[id_len] = '\0';
      if (strncmp(sid, prefix, prefix_len) != 0)
         continue;
      char path[MAX_PATH_LEN];
      snprintf(path, sizeof(path), "%s/%s", config_dir, ent->d_name);
      struct stat st;
      if (stat(path, &st) != 0 || st.st_mtime <= best_mtime)
         continue;
      snprintf(best_sid, sizeof(best_sid), "%s", sid);
      best_mtime = st.st_mtime;
   }
   closedir(d);
   return strdup(best_sid[0] ? best_sid : prefix);
}

int client_session_brief(int argc, char **argv)
{
   const char *sid_arg = NULL;
   int list_mode = 0;
   for (int i = 0; i < argc; i++)
   {
      if (strcmp(argv[i], "--session") == 0 && i + 1 < argc)
         sid_arg = argv[++i];
      else if (strcmp(argv[i], "--list") == 0)
         list_mode = 1;
      else if (argv[i][0] != '-' && !sid_arg)
         sid_arg = argv[i];
      else
      {
         fprintf(stderr, "usage: aimee session brief [--session <sid>] [--list]\n");
         return 2;
      }
   }

   const char *config_dir = aimee_home();
   if (!config_dir || !config_dir[0])
   {
      fprintf(stderr, "aimee home is unavailable; set AIMEE_HOME or HOME\n");
      return 1;
   }

   if (list_mode)
      return client_session_brief_list(config_dir);

   char *resolved_sid = NULL;
   if (!sid_arg)
   {
      resolved_sid = client_session_brief_sid_from_cwd(config_dir);
      if (!resolved_sid)
         resolved_sid = client_session_brief_latest_sid(config_dir);
      if (!resolved_sid)
      {
         fprintf(stderr, "No session briefs found. Run `aimee session-start` first.\n");
         return 1;
      }
      sid_arg = resolved_sid;
   }

   char path[MAX_PATH_LEN];
   snprintf(path, sizeof(path), "%s/session-%s.brief.md", config_dir, sid_arg);
   FILE *fp = fopen(path, "r");
   if (!fp)
   {
      fprintf(stderr, "No brief for session %s (expected at %s).\n", sid_arg, path);
      free(resolved_sid);
      return 1;
   }

   char buf[4096];
   size_t n;
   while ((n = fread(buf, 1, sizeof(buf), fp)) > 0)
      fwrite(buf, 1, n, stdout);
   fclose(fp);
   free(resolved_sid);
   return 0;
}

/* `aimee claude-proxy enable|disable [server_url] [token]` — opt-in routing of
 * Claude Code through aimee's Anthropic Messages ingress (POST /v1/messages).
 * Off by default; enabling rewrites ~/.claude/settings.json env to reroute ALL
 * Claude Code traffic (including live sessions) to aimee's primary model.
 * URL/token come from positional args, else AIMEE_SERVER_URL /
 * AIMEE_SERVER_TOKEN. Runs locally — no server round-trip. */
int cli_claude_proxy(int argc, char **argv)
{
   const char *action = (argc >= 1) ? argv[0] : "";
   int enable;

   if (strcmp(action, "enable") == 0)
      enable = 1;
   else if (strcmp(action, "disable") == 0)
      enable = 0;
   else
   {
      fprintf(stderr, "Usage: aimee claude-proxy enable|disable [server_url] [token]\n");
      return 2;
   }

   if (!enable)
   {
      if (claude_code_proxy_configure(NULL, NULL, 0) != 0)
      {
         fprintf(stderr, "claude-proxy: failed to update ~/.claude/settings.json\n");
         return 1;
      }
      fprintf(stderr, "claude-proxy: disabled — Claude Code restored to its default endpoint.\n");
      return 0;
   }

   const char *url = (argc >= 2) ? argv[1] : getenv("AIMEE_SERVER_URL");
   const char *token = (argc >= 3) ? argv[2] : getenv("AIMEE_SERVER_TOKEN");
   if (!url || !url[0])
   {
      fprintf(stderr, "claude-proxy: no server URL — pass one or set AIMEE_SERVER_URL\n"
                      "  e.g. aimee claude-proxy enable http://127.0.0.1:8910 <bearer>\n");
      return 2;
   }
   if (claude_code_proxy_configure(url, token, 1) != 0)
   {
      fprintf(stderr, "claude-proxy: failed to update ~/.claude/settings.json\n");
      return 1;
   }
   fprintf(stderr,
           "claude-proxy: enabled — Claude Code now routes through aimee (%s) to your primary "
           "agent.\n  This reroutes ALL Claude Code sessions, including running ones. "
           "Run 'aimee claude-proxy disable' to revert.\n",
           url);
   return 0;
}
