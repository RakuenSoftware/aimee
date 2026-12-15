/* platform_ipc.c: thin compatibility shim forwarding POSIX UDS IPC to ouroboros-platform. */
#include "platform_ipc.h"

#include <ouroboros/platform/ipc.h>

int platform_ipc_listen(const char *path, int backlog)
{
   return ouro_ipc_listen(path, backlog);
}

int platform_ipc_accept(int listen_fd)
{
   return ouro_ipc_accept(listen_fd);
}

int platform_ipc_connect(const char *path, int timeout_ms)
{
   return ouro_ipc_connect(path, timeout_ms);
}

int platform_ipc_probe(const char *path)
{
   return ouro_ipc_probe(path);
}

void platform_ipc_close(int fd)
{
   ouro_ipc_close(fd);
}

void platform_ipc_cleanup_stale(const char *path)
{
   ouro_ipc_cleanup_stale(path);
}
