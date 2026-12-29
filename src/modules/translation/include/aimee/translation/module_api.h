/* Wire constants for the Go translation module (principal_ref = 4). */
#ifndef AIMEE_TRANSLATION_MODULE_API_H
#define AIMEE_TRANSLATION_MODULE_API_H 1

#include <stdint.h>

#define AIMEE_TRANSLATION_STAGE_REQUEST      1u
#define AIMEE_TRANSLATION_EVENT_REQUEST      5121u
#define AIMEE_TRANSLATION_STAGE_RESPONSE     2u
#define AIMEE_TRANSLATION_EVENT_RESPONSE     5122u
#define AIMEE_TRANSLATION_STAGE_STREAM_DELTA 3u
#define AIMEE_TRANSLATION_EVENT_STREAM_DELTA 5123u

char *server_module_translate_payload(uint32_t event_kind, uint32_t stage_id,
                                      const char *source_wire, const char *target_wire,
                                      const char *payload_json);

#endif
