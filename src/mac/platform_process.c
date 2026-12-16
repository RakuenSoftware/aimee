/* platform_process.c: macOS shim delegating to ouroboros-platform process.h. */
#include "platform_process.h"
#include <ouroboros/platform/process.h>

int platform_get_exe_path(char *buf, size_t size)
{
   return ouro_get_exe_path(buf, size);
}
