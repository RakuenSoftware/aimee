/* cli_session_pty.c: thin shim delegating PTY lifecycle/streaming to ouroboros-platform pty.h. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "cli_session_pty.h"
#include "cli_session.h"
#include "util.h"

#include <errno.h>
#include <ouroboros/platform/pty.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static pthread_mutex_t g_override_lock = PTHREAD_MUTEX_INITIALIZER;
static char g_attach_override[256];
static int g_forwarding_enabled = 0;

void cli_session_pty_set_forwarding(int on)
{
   g_forwarding_enabled = on ? 1 : 0;
}

int cli_session_pty_forwarding_enabled(void)
{
   return g_forwarding_enabled;
}

void cli_session_pty_set_attach_override(const char *cmd)
{
   pthread_mutex_lock(&g_override_lock);
   snprintf(g_attach_override, sizeof(g_attach_override), "%s", cmd ? cmd : "");
   pthread_mutex_unlock(&g_override_lock);
}

static void tmux_cleanup(void *ctx)
{
   char *name = (char *)ctx;
   if (!name)
      return;
   if (name[0])
   {
      char cmd[CLI_SESSION_NAME_MAX + 64];
      snprintf(cmd, sizeof(cmd), "tmux kill-session -t '%s' 2>/dev/null", name);
      int rc;
      char *out = run_cmd(cmd, &rc);
      free(out);
   }
   free(name);
}

int cli_session_pty_ensure(const char *id, const char *cli_cmd, const char *work_dir, int rows,
                           int cols, char *err, size_t errn)
{
   if (err && errn)
      err[0] = '\0';
   if (!id || !id[0])
   {
      if (err)
         snprintf(err, errn, "missing session id");
      return -1;
   }

   char override[256];
   pthread_mutex_lock(&g_override_lock);
   snprintf(override, sizeof(override), "%s", g_attach_override);
   pthread_mutex_unlock(&g_override_lock);

   char attach_cmd[512];
   char *tmux_name = NULL;
   if (override[0])
   {
      snprintf(attach_cmd, sizeof(attach_cmd), "%s", override);
   }
   else
   {
      tmux_name = cli_session_make_name(id, "pty");
      if (!tmux_name)
      {
         if (err)
            snprintf(err, errn, "out of memory");
         return -1;
      }
      cli_session_t tsess;
      int rc = cli_session_create(&tsess, tmux_name, (cli_cmd && cli_cmd[0]) ? cli_cmd : "claude",
                                  work_dir, 1 /*reuse*/);
      if (rc != 0)
      {
         free(tmux_name);
         if (err)
            snprintf(err, errn, "failed to create tmux session");
         return -1;
      }
      char *esc = shell_quote(tmux_name);
      snprintf(attach_cmd, sizeof(attach_cmd), "tmux attach -t %s", esc);
      free(esc);
   }

   return ouro_pty_ensure(id, attach_cmd, rows, cols, tmux_name ? tmux_cleanup : NULL, tmux_name,
                          err, errn);
}

int cli_session_pty_input(const char *id, const unsigned char *data, size_t len)
{
   return ouro_pty_input(id, data, len);
}

int cli_session_pty_resize(const char *id, int rows, int cols)
{
   return ouro_pty_resize(id, rows, cols);
}

static int write_all_fd(int fd, const char *buf, size_t len)
{
   size_t off = 0;
   while (off < len)
   {
      ssize_t w = write(fd, buf + off, len - off);
      if (w < 0)
      {
         if (errno == EINTR)
            continue;
         return -1;
      }
      if (w == 0)
         return -1;
      off += (size_t)w;
   }
   return 0;
}

typedef struct
{
   int client_fd;
   char *frame;
   size_t frame_cap;
} pty_sse_ctx_t;

static int sse_on_data(const unsigned char *data, size_t len, void *ctx)
{
   pty_sse_ctx_t *c = (pty_sse_ctx_t *)ctx;
   size_t b64n = aimee_base64_encode(data, len, c->frame + 6, c->frame_cap - 8);
   memcpy(c->frame, "data: ", 6);
   c->frame[6 + b64n] = '\n';
   c->frame[6 + b64n + 1] = '\n';
   return write_all_fd(c->client_fd, c->frame, 6 + b64n + 2);
}

static int sse_on_heartbeat(void *ctx)
{
   pty_sse_ctx_t *c = (pty_sse_ctx_t *)ctx;
   return write_all_fd(c->client_fd, ":hb\n\n", 5);
}

int cli_session_pty_stream(const char *id, int client_fd)
{
   size_t cap = aimee_base64_encoded_len(4096) + 16;
   char *frame = malloc(cap);
   if (!frame)
      return -1;
   pty_sse_ctx_t ctx = {.client_fd = client_fd, .frame = frame, .frame_cap = cap};
   int rc = ouro_pty_stream(id, sse_on_data, sse_on_heartbeat, &ctx);
   free(frame);
   return rc;
}

void cli_session_pty_kill(const char *id)
{
   ouro_pty_kill(id);
}
