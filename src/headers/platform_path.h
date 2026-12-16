/*
 * platform_path.h: portable path and directory abstractions forwarded to ouroboros-platform.
 */
#ifndef DEC_PLATFORM_PATH_H
#define DEC_PLATFORM_PATH_H 1

#include "aimee_home.h"
#include "platform.h"
#include <ouroboros/platform/path.h>
#include <stddef.h>

static inline const char *platform_home_dir(void)
{
   return ouro_home_dir();
}

static inline const char *platform_config_dir(void)
{
   return aimee_home();
}

static inline char platform_path_sep(void)
{
   return ouro_path_sep();
}

static inline int platform_mkdir_p(const char *path, int mode)
{
   return ouro_mkdir_p(path, mode);
}

static inline int platform_unlink(const char *path)
{
   return ouro_unlink(path);
}

static inline int platform_set_permissions(const char *path, int mode)
{
   return ouro_set_permissions(path, mode);
}

static inline int platform_path_is_beneath(const char *root, const char *path)
{
   return ouro_path_is_beneath(root, path);
}

static inline int platform_getppid(void)
{
   return ouro_getppid();
}

#endif /* DEC_PLATFORM_PATH_H */
