/* Thin compatibility adapter forwarding platform_ipc_peer_cred to ouroboros-platform. */
#include "platform_ipc.h"

#include <ouroboros/platform/ipc.h>

int platform_ipc_peer_cred(int fd, platform_peer_cred_t *out)
{
   ouro_peer_cred_t cred;
   if (ouro_ipc_peer_cred(fd, &cred) != 0)
      return -1;
   out->uid = cred.uid;
   out->gid = cred.gid;
   out->pid = cred.pid;
   return 0;
}
