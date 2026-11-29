/* Thin compatibility adapter forwarding aimee/audit/audit_worm_chain.h to
 * ouroboros-audit (ouroboros/audit/worm_chain.h). */
#include <aimee/audit/audit_worm_chain.h>
#include <ouroboros/audit/worm_chain.h>

#include <stdio.h>

#include "aimee_home.h"

void audit_worm_hex32(const unsigned char in[32], char out[65])
{
   ouro_worm_hex32(in, out);
}

void audit_worm_row_hash(long long seq, const char *actor_role, const char *actor_principal,
                         const char *action, const char *subject, const char *verdict,
                         const char *key_id, const char *detail, const char *prev_hash,
                         char out_hex[65])
{
   ouro_worm_row_hash_v1(AUDIT_WORM_DOMAIN, seq, actor_role, actor_principal, action, subject,
                         verdict, key_id, detail, prev_hash, out_hex);
}

void audit_worm_row_hash_v2(long long seq, const char *ts, const char *actor_role,
                            const char *actor_principal, const char *actor_issuer,
                            const char *actor_subject, const char *transport_cn, long long team_id,
                            const char *selected_default_from, const char *action,
                            const char *subject, const char *verdict, const char *key_id,
                            const char *detail, const char *prev_hash, char out_hex[65])
{
   ouro_worm_row_hash_v2(AUDIT_WORM_DOMAIN_V2, seq, ts, actor_role, actor_principal, actor_issuer,
                         actor_subject, transport_cn, team_id, selected_default_from, action,
                         subject, verdict, key_id, detail, prev_hash, out_hex);
}

void audit_worm_ckpt_mac(const unsigned char key[32], const char *head_hash, long long head_seq,
                         const char *key_id, char out_hex[65])
{
   ouro_worm_ckpt_mac(AUDIT_WORM_DOMAIN, key, head_hash, head_seq, key_id, out_hex);
}

int audit_worm_chain_key_load(unsigned char key[32], char key_id[17])
{
   char path[1024];
   int n = snprintf(path, sizeof path, "%s/.audit-chain-key", aimee_home());
   if (n <= 0 || (size_t)n >= sizeof path)
      return -1;
   return ouro_worm_chain_key_load_at(path, key, key_id);
}
