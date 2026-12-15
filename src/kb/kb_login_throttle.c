/* kb_login_throttle.c: thin shim delegating to ouroboros-connection login_throttle.h. */
#include "kb_login_throttle.h"
#include <ouroboros/connection/login_throttle.h>

void kb_login_throttle_set_peer(const char *peer_ip)
{
   ouro_login_throttle_set_peer(peer_ip);
}

int kb_login_throttle_peer_is_loopback(void)
{
   return ouro_login_throttle_peer_is_loopback();
}

int kb_login_throttle_check(const char *username, int64_t now)
{
   return ouro_login_throttle_check(username, now);
}

void kb_login_throttle_record_failure(const char *username, int64_t now)
{
   ouro_login_throttle_record_failure(username, now);
}

void kb_login_throttle_record_success(const char *username)
{
   ouro_login_throttle_record_success(username);
}

void kb_login_throttle_reset(void)
{
   ouro_login_throttle_reset();
}

void kb_login_throttle_set_seed_for_test(uint64_t seed)
{
   ouro_login_throttle_set_seed_for_test(seed);
}
