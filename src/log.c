/* log.c: structured logging with levels and security audit trail.
 * Delegates core leveled/rotating logging to ouroboros/platform/log.h. */
#include "log.h"
#include "platform_path.h"
#include <ouroboros/platform/log.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* Forward declaration to avoid circular header dependency */
const char *config_default_dir(void);

static FILE *audit_fp = NULL;
static pthread_mutex_t audit_mutex = PTHREAD_MUTEX_INITIALIZER;

#define AUDIT_MAX_SIZE  (10 * 1024 * 1024) /* 10MB */
#define AUDIT_MAX_FILES 5

void log_init(log_level_t level)
{
   ouro_log_init((ouro_log_level_t)level, "AIMEE_LOG_LEVEL");
}

void log_set_level(log_level_t level)
{
   ouro_log_set_level((ouro_log_level_t)level);
}

log_level_t log_get_level(void)
{
   return (log_level_t)ouro_log_get_level();
}

int log_parse_level(const char *str, log_level_t *out)
{
   if (!out)
      return -1;
   ouro_log_level_t lvl = OURO_LOG_INFO;
   if (ouro_log_parse_level(str, &lvl) != 0)
      return -1;
   *out = (log_level_t)lvl;
   return 0;
}

void log_set_rotating_sink(const char *path)
{
   ouro_log_set_rotating_sink(path);
}

void aimee_log(log_level_t level, const char *module, const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);
   ouro_logv((ouro_log_level_t)level, module ? module : "aimee", fmt, ap);
   va_end(ap);
}

/* Last audit event key on this thread. */
static __thread char g_last_audit_event[48];
void audit_last_event_reset(void)
{
   g_last_audit_event[0] = '\0';
}
const char *audit_last_event(void)
{
   return g_last_audit_event;
}

void audit_log_open(void)
{
   if (audit_fp)
      return;

   char path[4096];
   snprintf(path, sizeof(path), "%s/audit.log", config_default_dir());

   ouro_log_rotate_file(path, AUDIT_MAX_SIZE, AUDIT_MAX_FILES);

   audit_fp = fopen(path, "a");
   if (audit_fp)
      platform_set_permissions(path, 0600);
}

void audit_log_close(void)
{
   if (audit_fp)
   {
      fclose(audit_fp);
      audit_fp = NULL;
   }
}

static void audit_maybe_rotate_locked(void)
{
   if (!audit_fp)
      return;
   char path[4096];
   snprintf(path, sizeof(path), "%s/audit.log", config_default_dir());
   struct stat st;
   if (stat(path, &st) == 0 && st.st_size >= AUDIT_MAX_SIZE)
   {
      fclose(audit_fp);
      audit_fp = NULL;
      ouro_log_rotate_file(path, AUDIT_MAX_SIZE, AUDIT_MAX_FILES);
      audit_fp = fopen(path, "a");
      if (audit_fp)
         platform_set_permissions(path, 0600);
   }
}

void audit_action_log(const char *actor, const char *tool, const char *args_hash,
                      const char *command, const char *mode, const char *reason_code,
                      const char *verdict, long long task_id)
{
   char ts[32];
   ouro_log_format_utc(ts, sizeof(ts));

   char e_actor[128], e_tool[128], e_hash[96], e_cmd[320], e_mode[64], e_reason[96], e_verdict[32];
   ouro_log_json_escape(e_actor, sizeof e_actor, actor);
   ouro_log_json_escape(e_tool, sizeof e_tool, tool);
   ouro_log_json_escape(e_hash, sizeof e_hash, args_hash);
   ouro_log_json_escape(e_cmd, sizeof e_cmd, command);
   ouro_log_json_escape(e_mode, sizeof e_mode, mode);
   ouro_log_json_escape(e_reason, sizeof e_reason, reason_code);
   ouro_log_json_escape(e_verdict, sizeof e_verdict, verdict);

   pthread_mutex_lock(&audit_mutex);

   if (audit_fp)
   {
      fprintf(audit_fp,
              "{\"ts\":\"%s\",\"kind\":\"tool_action\",\"actor\":\"%s\",\"tool\":\"%s\","
              "\"args_hash\":\"%s\",\"command\":\"%s\",\"mode\":\"%s\",\"reason_code\":\"%s\","
              "\"verdict\":\"%s\",\"task_id\":%lld}\n",
              ts, e_actor, e_tool, e_hash, e_cmd, e_mode, e_reason, e_verdict, task_id);
      fflush(audit_fp);
      audit_maybe_rotate_locked();
   }

   pthread_mutex_unlock(&audit_mutex);
}

void audit_log(const char *event_type, const char *fmt, ...)
{
   snprintf(g_last_audit_event, sizeof g_last_audit_event, "%s", event_type ? event_type : "");
   char ts[32];
   ouro_log_format_utc(ts, sizeof(ts));

   char message[2048];
   va_list ap;
   va_start(ap, fmt);
   vsnprintf(message, sizeof(message), fmt, ap);
   va_end(ap);

   pthread_mutex_lock(&audit_mutex);

   fprintf(stderr, "%s AUDIT %s: %s\n", ts, event_type, message);

   if (audit_fp)
   {
      char escaped[4096];
      ouro_log_json_escape(escaped, sizeof(escaped), message);
      fprintf(audit_fp, "{\"ts\":\"%s\",\"event\":\"%s\",\"detail\":\"%s\"}\n", ts, event_type,
              escaped);
      fflush(audit_fp);
      audit_maybe_rotate_locked();
   }

   pthread_mutex_unlock(&audit_mutex);
}
