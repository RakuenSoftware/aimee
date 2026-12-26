#ifndef AIMEE_LIB_PROTECTED_ARENA_H
#define AIMEE_LIB_PROTECTED_ARENA_H

#include <openssl/crypto.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#ifdef __linux__
#include <sys/mman.h>
#include <unistd.h>
#endif

static inline void *aimee_protected_arena_alloc(size_t need, size_t *mapped_out)
{
#if defined(__linux__) && defined(MADV_DONTDUMP) && defined(MADV_WIPEONFORK)
   if (!mapped_out || need == 0)
      return NULL;
   long page = sysconf(_SC_PAGESIZE);
   if (page <= 0 || need > SIZE_MAX - (size_t)page)
      return NULL;
   size_t n = ((need + (size_t)page - 1U) / (size_t)page) * (size_t)page;
   void *p = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
   if (p == MAP_FAILED)
      return NULL;
   if (mlock(p, n) != 0 || madvise(p, n, MADV_DONTDUMP) != 0 || madvise(p, n, MADV_WIPEONFORK) != 0)
   {
      OPENSSL_cleanse(p, n);
      (void)munlock(p, n);
      (void)munmap(p, n);
      return NULL;
   }
   *mapped_out = n;
   return p;
#else
   (void)need;
   if (mapped_out)
      *mapped_out = 0;
   return NULL;
#endif
}

static inline void aimee_protected_arena_free(void *arena, size_t mapped)
{
   if (!arena)
      return;
   OPENSSL_cleanse(arena, mapped);
#if defined(__linux__) && defined(MADV_DONTDUMP) && defined(MADV_WIPEONFORK)
   (void)munlock(arena, mapped);
   (void)munmap(arena, mapped);
#else
   (void)mapped;
#endif
}

#endif /* AIMEE_LIB_PROTECTED_ARENA_H */
