#ifndef AIMEE_KB_MODULE_STAGE_ADAPTERS_H
#define AIMEE_KB_MODULE_STAGE_ADAPTERS_H 1

/* Install aimee-kb's production seams for separately supervised process
 * modules. Call once after configuring the daemon module runtime. */
#include <stdint.h>
void kb_module_stage_adapters_configure(void);
char *kb_module_translate_payload(uint32_t event_kind, uint32_t stage_id, const char *source_wire,
                                  const char *target_wire, const char *payload_json);

#endif
