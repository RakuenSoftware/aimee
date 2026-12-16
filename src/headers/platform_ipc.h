/*
 * platform_ipc.h: portable IPC abstraction.
 */
#ifndef DEC_PLATFORM_IPC_H
#define DEC_PLATFORM_IPC_H 1

#include "platform.h"
#include <ouroboros/platform/ipc.h>
#include <stddef.h>

#ifndef AIMEE_WINDOWS
#include <sys/types.h>
typedef struct
{
   uid_t uid;
   gid_t gid;
   pid_t pid;
} platform_peer_cred_t;
#else
typedef struct
{
   unsigned long uid;
   unsigned long gid;
   unsigned long pid;
} platform_peer_cred_t;
#endif

#ifdef AIMEE_WINDOWS
static inline int platform_ipc_listen(const char *path, int backlog)
{
   return ouro_ipc_listen(path, backlog);
}

static inline int platform_ipc_accept(int listen_fd)
{
   return ouro_ipc_accept(listen_fd);
}

static inline int platform_ipc_connect(const char *path, int timeout_ms)
{
   return ouro_ipc_connect(path, timeout_ms);
}

static inline int platform_ipc_probe(const char *path)
{
   return ouro_ipc_probe(path);
}

static inline void platform_ipc_close(int fd)
{
   ouro_ipc_close(fd);
}

static inline void platform_ipc_cleanup_stale(const char *path)
{
   ouro_ipc_cleanup_stale(path);
}
#else
int platform_ipc_listen(const char *path, int backlog);
int platform_ipc_accept(int listen_fd);
int platform_ipc_connect(const char *path, int timeout_ms);
int platform_ipc_probe(const char *path);
void platform_ipc_close(int fd);
void platform_ipc_cleanup_stale(const char *path);
#endif

#if defined(AIMEE_LINUX) || defined(AIMEE_WINDOWS)
static inline int platform_ipc_peer_cred(int fd, platform_peer_cred_t *out)
{
   if (!out)
      return -1;
   ouro_peer_cred_t cred;
   if (ouro_ipc_peer_cred(fd, &cred) != 0)
      return -1;
   out->uid = cred.uid;
   out->gid = cred.gid;
   out->pid = cred.pid;
   return 0;
}
#else
int platform_ipc_peer_cred(int fd, platform_peer_cred_t *out);
#endif

#endif /* DEC_PLATFORM_IPC_H */
