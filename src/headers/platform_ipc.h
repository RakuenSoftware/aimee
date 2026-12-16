/*
 * platform_ipc.h: portable IPC abstraction.
 *
 * Linux/macOS use Unix domain sockets, Windows uses named pipes.
 * Provides listen/accept/connect/close operations.
 */
#ifndef DEC_PLATFORM_IPC_H
#define DEC_PLATFORM_IPC_H 1

#include "platform.h"
#include <stddef.h>

#ifndef AIMEE_WINDOWS
#include <sys/types.h>
/* Peer credential information extracted from the connection. */
typedef struct
{
   uid_t uid;
   gid_t gid;
   pid_t pid;
} platform_peer_cred_t;
#else
/* On Windows, peer credentials use DWORD (process/user identifiers). */
typedef struct
{
   unsigned long uid;
   unsigned long gid;
   unsigned long pid;
} platform_peer_cred_t;
#endif

#ifdef AIMEE_WINDOWS
#include <ouroboros/platform/ipc.h>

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

static inline int platform_ipc_peer_cred(int fd, platform_peer_cred_t *out)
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

static inline void platform_ipc_cleanup_stale(const char *path)
{
   ouro_ipc_cleanup_stale(path);
}
#else
/* Create a listening IPC endpoint at |path|.
 * On POSIX: creates a Unix domain socket.
 * On Windows: creates a named pipe (future).
 * The socket is set non-blocking.
 * Returns the fd on success, -1 on error. */
int platform_ipc_listen(const char *path, int backlog);

/* Accept a connection from a listening IPC endpoint.
 * Returns the new fd on success, -1 on error/EAGAIN. */
int platform_ipc_accept(int listen_fd);

/* Connect to an IPC endpoint at |path| with a timeout (ms).
 * Returns the fd on success, -1 on error. */
int platform_ipc_connect(const char *path, int timeout_ms);

/* Try to connect without blocking. Returns 0 on success, -1 on error.
 * Used for stale socket detection. */
int platform_ipc_probe(const char *path);

/* Close an IPC connection. */
void platform_ipc_close(int fd);

/* Extract peer credentials from a connected IPC socket.
 * Returns 0 on success, -1 on error or unsupported. */
int platform_ipc_peer_cred(int fd, platform_peer_cred_t *out);

/* Check if a socket file exists and remove it if stale. */
void platform_ipc_cleanup_stale(const char *path);
#endif

#endif /* DEC_PLATFORM_IPC_H */
