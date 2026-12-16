/* pam_auth.h — PAM credential check forwarded to ouroboros-platform. */
#ifndef DEC_PAM_AUTH_H
#define DEC_PAM_AUTH_H

#include <ouroboros/platform/pam.h>

static inline int pam_check_credentials(const char *user, const char *password)
{
   return ouro_pam_check_credentials("aimee", user, password);
}

#endif /* DEC_PAM_AUTH_H */
