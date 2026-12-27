#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "kb_mgmt_cli_common.h"

#include <fcntl.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int kb_mgmt_cli_root_owned_fixed_file(const char *path, int executable)
{
   struct stat st;
   char parent[4096];
   if (!path || path[0] != '/' || strlen(path) >= sizeof(parent) || lstat(path, &st) != 0 ||
       !S_ISREG(st.st_mode) || st.st_uid != 0 || (st.st_mode & 022) ||
       (executable && !(st.st_mode & 0111)))
      return 0;
   memcpy(parent, path, strlen(path) + 1);
   char *slash = strrchr(parent, '/');
   if (!slash)
      return 0;
   if (slash == parent)
      parent[1] = '\0';
   else
      *slash = '\0';
   for (;;)
   {
      if (lstat(parent, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != 0 || (st.st_mode & 022))
         return 0;
      if (parent[0] == '/' && parent[1] == '\0')
         return 1;
      slash = strrchr(parent, '/');
      if (!slash)
         return 0;
      if (slash == parent)
         parent[1] = '\0';
      else
         *slash = '\0';
   }
}

int kb_mgmt_cli_silence_stderr(int *saved)
{
   int nullfd = open("/dev/null", O_WRONLY | O_CLOEXEC);
   if (!saved || nullfd < 0)
      return -1;
   *saved = dup(STDERR_FILENO);
   int ok = *saved >= 0 && dup2(nullfd, STDERR_FILENO) >= 0;
   (void)close(nullfd);
   if (!ok)
   {
      if (*saved >= 0)
         (void)close(*saved);
      *saved = -1;
      return -1;
   }
   return 0;
}

int kb_mgmt_cli_restore_stderr(int *saved)
{
   if (!saved || *saved < 0)
      return -1;
   int rc = dup2(*saved, STDERR_FILENO);
   int close_rc = close(*saved);
   *saved = -1;
   return rc < 0 || close_rc != 0 ? -1 : 0;
}

int kb_mgmt_cli_public_identity_digest(const char *path, uint8_t digest[32])
{
   uint8_t key[32], extra;
   int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
   if (fd < 0)
      return -1;
   ssize_t n = read(fd, key, sizeof(key));
   ssize_t tail = n == (ssize_t)sizeof(key) ? read(fd, &extra, 1) : -1;
   int close_rc = close(fd);
   unsigned int digest_len = 0;
   int ok = n == (ssize_t)sizeof(key) && tail == 0 && close_rc == 0 &&
            EVP_Digest(key, sizeof(key), digest, &digest_len, EVP_sha256(), NULL) == 1 &&
            digest_len == 32;
   OPENSSL_cleanse(key, sizeof(key));
   if (!ok)
      OPENSSL_cleanse(digest, 32);
   return ok ? 0 : -1;
}
