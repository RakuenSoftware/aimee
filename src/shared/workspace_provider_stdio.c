/* workspace_provider_stdio.c: portable stdio read_all / write_all / append
 * primitives shared by posix/workspace_provider.c and windows/workspace_provider.c. */
#include "modules/workspace/workspace_provider.h"

#include <stdio.h>
#include <stdlib.h>

int ws_stdio_read_all(const workspace_provider_t *p, const char *path, char **out, size_t *len)
{
   (void)p;
   if (out)
      *out = NULL;
   if (len)
      *len = 0;
   if (!path || !out)
      return -1;

   FILE *f = fopen(path, "rb");
   if (!f)
      return -1;
   if (fseek(f, 0, SEEK_END) != 0)
   {
      fclose(f);
      return -1;
   }
   long sz = ftell(f);
   if (sz < 0 || fseek(f, 0, SEEK_SET) != 0)
   {
      fclose(f);
      return -1;
   }
   char *buf = malloc((size_t)sz + 1);
   if (!buf)
   {
      fclose(f);
      return -1;
   }
   size_t rd = fread(buf, 1, (size_t)sz, f);
   if (ferror(f))
   {
      free(buf);
      fclose(f);
      return -1;
   }
   fclose(f);
   buf[rd] = '\0';
   *out = buf;
   if (len)
      *len = rd;
   return 0;
}

int ws_stdio_write_all(const workspace_provider_t *p, const char *path, const char *data,
                       size_t len)
{
   (void)p;
   if (!path)
      return -1;

   FILE *f = fopen(path, "wb");
   if (!f)
      return -1;
   if (len > 0 && data && fwrite(data, 1, len, f) != len)
   {
      fclose(f);
      return -1;
   }
   if (fclose(f) != 0)
      return -1;
   return 0;
}

int ws_stdio_append(const workspace_provider_t *p, const char *path, const char *data, size_t len)
{
   (void)p;
   if (!path)
      return -1;

   FILE *f = fopen(path, "ab");
   if (!f)
      return -1;
   if (len > 0 && data && fwrite(data, 1, len, f) != len)
   {
      fclose(f);
      return -1;
   }
   if (fclose(f) != 0)
      return -1;
   return 0;
}

void ws_provider_free_list(char **entries, int count)
{
   if (!entries)
      return;
   for (int i = 0; i < count; i++)
      free(entries[i]);
   free(entries);
}
