/* platform_ipc.c: named-pipe IPC (Windows) — shim over ouroboros/platform/ipc.h */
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

int platform_ipc_peer_cred(int fd, platform_peer_cred_t *out)
{
   if (!out)
      return -1;
   ouro_peer_cred_t cred;
   if (ouro_ipc_peer_cred(fd, &cred) != 0)
      return -1;
   out->pid = cred.pid;
   out->uid = cred.uid;
   out->gid = cred.gid;
   return 0;
}

void platform_ipc_cleanup_stale(const char *path)
{
   ouro_ipc_cleanup_stale(path);
}
