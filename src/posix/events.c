/* events.c: thin shim delegating detached shell launch to ouroboros-platform process.h. */
#include "aimee.h"
#include "log.h"
#include <errno.h>
#include <ouroboros/platform/process.h>
#include <string.h>

void platform_events_deliver_detached(const char *cmd)
{
   if (ouro_spawn_detached_shell(cmd) != 0)
      aimee_log(LOG_ERROR, "notify", "fork failed: %s", strerror(errno));
}
