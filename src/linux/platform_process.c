/* platform_process.c: thin compatibility shim forwarding exe path lookup to ouroboros-platform. */
#include "platform_process.h"

#include <ouroboros/platform/process.h>

int platform_get_exe_path(char *buf, size_t size)
{
   return ouro_get_exe_path(buf, size);
}
