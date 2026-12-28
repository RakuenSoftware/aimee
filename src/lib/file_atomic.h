/* file_atomic.h: safe atomic file write helpers (mkstemp + write_all + fsync + rename). */
#ifndef AIMEE_LIB_FILE_ATOMIC_H
#define AIMEE_LIB_FILE_ATOMIC_H 1

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Atomically write `len` bytes to `path` with file mode `mode` (e.g. 0600 or
 * 0644). Uses mkstemp("<path>.XXXXXX") so a pre-planted symlink or file cannot
 * be followed or clobbered, loops short/EINTR writes, fsyncs, verifies close(),
 * and atomically renames onto `path`. Returns 0 on success, -1 on error (with
 * the temporary file unlinked and errno preserved). */
static inline int aimee_write_file_atomic(const char *path, const void *data, size_t len,
                                          mode_t mode)
{
   if (!path || !path[0])
      return -1;
   size_t plen = strlen(path);
   char *tmp = (char *)malloc(plen + 8);
   if (!tmp)
      return -1;
   memcpy(tmp, path, plen);
   memcpy(tmp + plen, ".XXXXXX", 8);

   int fd = mkstemp(tmp);
   if (fd < 0)
   {
      int saved = errno;
      free(tmp);
      errno = saved;
      return -1;
   }

   const unsigned char *p = (const unsigned char *)data;
   size_t rem = len;
   int ok = 1;
   while (rem > 0)
   {
      ssize_t w = write(fd, p, rem);
      if (w < 0)
      {
         if (errno == EINTR)
            continue;
         ok = 0;
         break;
      }
      if (w == 0)
      {
         errno = EIO;
         ok = 0;
         break;
      }
      p += (size_t)w;
      rem -= (size_t)w;
   }
   if (ok && mode != 0600 && fchmod(fd, mode) != 0)
      ok = 0;
   if (ok && fsync(fd) != 0)
      ok = 0;
   if (close(fd) != 0)
      ok = 0;
   if (!ok || rename(tmp, path) != 0)
   {
      int saved = errno;
      unlink(tmp);
      free(tmp);
      errno = saved;
      return -1;
   }
   free(tmp);
   return 0;
}

static inline int aimee_write_string_atomic(const char *path, const char *str, mode_t mode)
{
   const char *s = str ? str : "";
   return aimee_write_file_atomic(path, s, strlen(s), mode);
}

#endif /* AIMEE_LIB_FILE_ATOMIC_H */
