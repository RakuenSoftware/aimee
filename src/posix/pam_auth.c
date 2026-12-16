/* pam_auth.c — PAM credential check forwarded to ouroboros-platform. */
#include "pam_auth.h"

#include <ouroboros/platform/pam.h>

int pam_check_credentials(const char *user, const char *password)
{
   return ouro_pam_check_credentials("aimee", user, password);
}
