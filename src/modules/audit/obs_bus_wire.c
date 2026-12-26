/* obs_bus_wire.c: wire serialization and key fingerprinting for the audit bus.
 * Separated from obs_bus.c so pure framing helpers stay outside the ring
 * adapter translation unit. */
#define _GNU_SOURCE
#include "obs_bus_wire.h"

#include "headers/aimee_sha256.h"
#include "log.h"

#include <stdio.h>
#include <string.h>

uint32_t obs_bus_wire_put_str(uint8_t *buf, uint32_t off, uint32_t cap, const char *s,
                              uint32_t maxlen)
{
   uint32_t l = s ? (uint32_t)strnlen(s, maxlen) : 0;
   if (off + 4 + l > cap)
      return 0; /* would overflow the slot; caller treats 0 as "does not fit" */
   memcpy(buf + off, &l, 4);
   off += 4;
   /* Sanitize control bytes as we copy. Some fields (a served MCP tool name, a
    * caller-supplied session id) are attacker-influenceable identity; a raw
    * newline or ANSI escape would let a hostile value forge an extra row in the
    * capture stream or inject terminal escapes into an --audit-replay dump. Every
    * legitimate field is printable, so mapping bytes < 0x20 and 0x7f to '?' is a
    * no-op for real data and closes the injection at the one serializer feeding
    * both the ledger and the capture tap. */
   for (uint32_t i = 0; i < l; i++)
   {
      unsigned char c = (unsigned char)s[i];
      buf[off + i] = (c < 0x20 || c == 0x7f) ? '?' : c;
   }
   return off + l;
}

/* Read a length-prefixed string into out (NUL-terminated, bounded by outcap).
 * Returns the new offset, or 0 on malformed input. */
uint32_t obs_bus_wire_get_str(const uint8_t *buf, uint32_t off, uint32_t len, char *out,
                              uint32_t outcap)
{
   uint32_t l;
   if (off + 4 > len)
      return 0;
   memcpy(&l, buf + off, 4);
   off += 4;
   if (off + l > len || l >= outcap)
      return 0;
   memcpy(out, buf + off, l);
   out[l] = '\0';
   return off + l;
}

uint32_t obs_bus_wire_serialize_row(uint8_t *buf, uint32_t cap, const char *actor, const char *tool,
                                    const char *args_hash, const char *command, const char *mode,
                                    const char *reason_code, const char *verdict, long long task_id)
{
   uint32_t off = 0;
   if (!(off = obs_bus_wire_put_str(buf, off, cap, actor, AB_ACTOR)))
      return 0;
   if (!(off = obs_bus_wire_put_str(buf, off, cap, tool, AB_TOOL)))
      return 0;
   if (!(off = obs_bus_wire_put_str(buf, off, cap, args_hash, AB_HASH)))
      return 0;
   if (!(off = obs_bus_wire_put_str(buf, off, cap, command, AB_COMMAND)))
      return 0;
   if (!(off = obs_bus_wire_put_str(buf, off, cap, mode, AB_MODE)))
      return 0;
   if (!(off = obs_bus_wire_put_str(buf, off, cap, reason_code, AB_REASON)))
      return 0;
   if (!(off = obs_bus_wire_put_str(buf, off, cap, verdict, AB_VERDICT)))
      return 0;
   if (off + 8 > cap)
      return 0;
   int64_t t = (int64_t)task_id;
   memcpy(buf + off, &t, 8);
   return off + 8;
}

/* Deserialize a row and write it to the ledger. Returns 1 if written, 0 if the
 * payload was malformed (dropped with a rate-limited warning, never crashes). */
int obs_bus_wire_write_row(const uint8_t *buf, uint32_t len)
{
   char actor[AB_ACTOR], tool[AB_TOOL], hash[AB_HASH], command[AB_COMMAND];
   char mode[AB_MODE], reason[AB_REASON], verdict[AB_VERDICT];
   uint32_t off = 0;
   if (!(off = obs_bus_wire_get_str(buf, off, len, actor, sizeof actor)) ||
       !(off = obs_bus_wire_get_str(buf, off, len, tool, sizeof tool)) ||
       !(off = obs_bus_wire_get_str(buf, off, len, hash, sizeof hash)) ||
       !(off = obs_bus_wire_get_str(buf, off, len, command, sizeof command)) ||
       !(off = obs_bus_wire_get_str(buf, off, len, mode, sizeof mode)) ||
       !(off = obs_bus_wire_get_str(buf, off, len, reason, sizeof reason)) ||
       !(off = obs_bus_wire_get_str(buf, off, len, verdict, sizeof verdict)) || off + 8 > len)
   {
      aimee_log(LOG_WARN, "obs_bus", "dropping malformed audit row (len=%u)", len);
      return 0;
   }
   int64_t task_id;
   memcpy(&task_id, buf + off, 8);
   audit_action_log(actor, tool, hash, command, mode, reason, verdict, (long long)task_id);
   return 1;
}

uint32_t obs_bus_wire_serialize_guardrail(uint8_t *buf, uint32_t cap, const guardrail_event_t *e)
{
   uint32_t off = 0;
   if (!(off = obs_bus_wire_put_str(buf, off, cap, e->session_id, sizeof e->session_id)) ||
       !(off = obs_bus_wire_put_str(buf, off, cap, e->tool_name, sizeof e->tool_name)))
      return 0;
   const double d[5] = {e->overall_risk, e->action_risk, e->diff_risk, e->drift_risk,
                        e->antipattern_similarity};
   if (off + sizeof d > cap)
      return 0;
   memcpy(buf + off, d, sizeof d);
   off += sizeof d;
   if (!(off = obs_bus_wire_put_str(buf, off, cap, e->recommendation, sizeof e->recommendation)) ||
       !(off = obs_bus_wire_put_str(buf, off, cap, e->labels, sizeof e->labels)) ||
       !(off = obs_bus_wire_put_str(buf, off, cap, e->final_action, sizeof e->final_action)) ||
       !(off = obs_bus_wire_put_str(buf, off, cap, e->explanation, sizeof e->explanation)))
      return 0;
   if (off + 4 > cap)
      return 0;
   int32_t dry = e->dry_run;
   memcpy(buf + off, &dry, 4);
   return off + 4;
}

int obs_bus_wire_deserialize_guardrail(const uint8_t *p, uint32_t len, guardrail_event_t *e)
{
   memset(e, 0, sizeof *e);
   uint32_t off = 0;
   if (!(off = obs_bus_wire_get_str(p, off, len, e->session_id, sizeof e->session_id)) ||
       !(off = obs_bus_wire_get_str(p, off, len, e->tool_name, sizeof e->tool_name)) ||
       off + 5 * 8 > len)
   {
      aimee_log(LOG_WARN, "obs_bus", "dropping malformed guardrail event (len=%u)", len);
      return 0;
   }
   double d[5];
   memcpy(d, p + off, sizeof d);
   off += sizeof d;
   e->overall_risk = d[0];
   e->action_risk = d[1];
   e->diff_risk = d[2];
   e->drift_risk = d[3];
   e->antipattern_similarity = d[4];
   if (!(off = obs_bus_wire_get_str(p, off, len, e->recommendation, sizeof e->recommendation)) ||
       !(off = obs_bus_wire_get_str(p, off, len, e->labels, sizeof e->labels)) ||
       !(off = obs_bus_wire_get_str(p, off, len, e->final_action, sizeof e->final_action)) ||
       !(off = obs_bus_wire_get_str(p, off, len, e->explanation, sizeof e->explanation)) ||
       off + 4 > len)
   {
      aimee_log(LOG_WARN, "obs_bus", "dropping malformed guardrail event (len=%u)", len);
      return 0;
   }
   int32_t dry;
   memcpy(&dry, p + off, 4);
   e->dry_run = dry;
   return 1;
}

uint32_t obs_bus_wire_serialize_durable(uint8_t *buf, uint32_t cap, const char *action,
                                        const char *subject, const char *verdict,
                                        const char *detail)
{
   uint32_t off = 0;
   if (!(off = obs_bus_wire_put_str(buf, off, cap, action, AB_DUR_ACTION)) ||
       !(off = obs_bus_wire_put_str(buf, off, cap, subject, AB_DUR_SUBJECT)) ||
       !(off = obs_bus_wire_put_str(buf, off, cap, verdict, AB_VERDICT)) ||
       !(off = obs_bus_wire_put_str(buf, off, cap, detail, AB_DUR_DETAIL)))
      return 0;
   return off;
}

void obs_bus_key_fingerprint(const char *kind, const char *key, char *out, size_t out_len)
{
   if (!out || out_len == 0)
      return;
   out[0] = '\0';
   if (out_len < 16)
      return;
   char buf[1200];
   int n = snprintf(buf, sizeof buf, "%s\x1f%s", kind ? kind : "", key ? key : "");
   size_t len = (n < 0) ? 0 : ((size_t)n < sizeof buf ? (size_t)n : sizeof buf);
   unsigned char dig[32];
   if (aimee_sha256_raw(buf, len, dig) != 0)
   {
      snprintf(out, out_len, "mk:?");
      return;
   }
   static const char hx[] = "0123456789abcdef";
   out[0] = 'm';
   out[1] = 'k';
   out[2] = ':';
   for (int i = 0; i < 6; i++)
   {
      out[3 + i * 2] = hx[(dig[i] >> 4) & 0xf];
      out[3 + i * 2 + 1] = hx[dig[i] & 0xf];
   }
   out[15] = '\0';
}
