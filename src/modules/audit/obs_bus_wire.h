#ifndef AIMEE_AUDIT_OBS_BUS_WIRE_H
#define AIMEE_AUDIT_OBS_BUS_WIRE_H

#include <aimee/audit/obs_bus.h>

#include <stdint.h>

/* Per-field caps for the audit bus wire form. Generous vs the emitter's inputs
 * (args_hash 68, command preview 288, the rest short) so nothing a caller
 * passes is clipped before it reaches the writer, which re-escapes and bounds
 * again. */
#define AB_ACTOR   128
#define AB_TOOL    256
#define AB_HASH    96
#define AB_COMMAND 512
#define AB_MODE    64
#define AB_REASON  128
#define AB_VERDICT 32

#define AB_DUR_ACTION  128
#define AB_DUR_SUBJECT 192
#define AB_DUR_DETAIL  768

uint32_t obs_bus_wire_put_str(uint8_t *buf, uint32_t off, uint32_t cap, const char *s,
                              uint32_t maxlen);
uint32_t obs_bus_wire_get_str(const uint8_t *buf, uint32_t off, uint32_t len, char *out,
                              uint32_t outcap);

uint32_t obs_bus_wire_serialize_row(uint8_t *buf, uint32_t cap, const char *actor, const char *tool,
                                    const char *args_hash, const char *command, const char *mode,
                                    const char *reason_code, const char *verdict,
                                    long long task_id);
int obs_bus_wire_write_row(const uint8_t *buf, uint32_t len);

uint32_t obs_bus_wire_serialize_guardrail(uint8_t *buf, uint32_t cap, const guardrail_event_t *e);
int obs_bus_wire_deserialize_guardrail(const uint8_t *p, uint32_t len, guardrail_event_t *out);

uint32_t obs_bus_wire_serialize_durable(uint8_t *buf, uint32_t cap, const char *action,
                                        const char *subject, const char *verdict,
                                        const char *detail);

#endif /* AIMEE_AUDIT_OBS_BUS_WIRE_H */
