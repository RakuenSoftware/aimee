/* kb_login_throttle.h — brute-force throttle forwarded to ouroboros-connection. */
#ifndef KB_LOGIN_THROTTLE_H
#define KB_LOGIN_THROTTLE_H

#include <ouroboros/connection/login_throttle.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define KB_LOGIN_THROTTLE_BUDGET        5
#define KB_LOGIN_THROTTLE_WINDOW_SEC    900
#define KB_LOGIN_THROTTLE_BASE_LOCK_SEC 30
#define KB_LOGIN_THROTTLE_MAX_LOCK_SEC  900

   static inline void kb_login_throttle_set_peer(const char *peer_ip)
   {
      ouro_login_throttle_set_peer(peer_ip);
   }

   static inline int kb_login_throttle_peer_is_loopback(void)
   {
      return ouro_login_throttle_peer_is_loopback();
   }

   static inline int kb_login_throttle_check(const char *username, int64_t now)
   {
      return ouro_login_throttle_check(username, now);
   }

   static inline void kb_login_throttle_record_failure(const char *username, int64_t now)
   {
      ouro_login_throttle_record_failure(username, now);
   }

   static inline void kb_login_throttle_record_success(const char *username)
   {
      ouro_login_throttle_record_success(username);
   }

   static inline void kb_login_throttle_reset(void)
   {
      ouro_login_throttle_reset();
   }

   static inline void kb_login_throttle_set_seed_for_test(uint64_t seed)
   {
      ouro_login_throttle_set_seed_for_test(seed);
   }

#ifdef __cplusplus
}
#endif

#endif /* KB_LOGIN_THROTTLE_H */
