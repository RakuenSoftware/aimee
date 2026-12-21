/* platform_path.c: thin compatibility shim forwarding POSIX path helpers to ouroboros-platform. */
#include "platform_path.h"
#include "aimee_home.h"

#include <ouroboros/platform/path.h>

const char *platform_home_dir(void)
{
   return ouro_home_dir();
}

const char *platform_config_dir(void)
{
   return aimee_home();
}

char platform_path_sep(void)
{
   return ouro_path_sep();
}

int platform_path_is_beneath(const char *root, const char *path)
{
   return ouro_path_is_beneath(root, path);
}

int platform_mkdir_p(const char *path, int mode)
{
   return ouro_mkdir_p(path, mode);
}

int platform_unlink(const char *path)
{
   return ouro_unlink(path);
}

int platform_set_permissions(const char *path, int mode)
{
   return ouro_set_permissions(path, mode);
}

int platform_getppid(void)
{
   return ouro_getppid();
}
