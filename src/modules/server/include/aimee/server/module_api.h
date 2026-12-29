/* Immutable server composition identity. JSON request: {"operation":"identity"}.
 * Reply: {"version":1,"role":"server","id":"<UUID>"}. No mutation operation. */
#ifndef AIMEE_SERVER_MODULE_API_H
#define AIMEE_SERVER_MODULE_API_H
#define AIMEE_SERVER_EVENT_IDENTITY    12801u
#define AIMEE_SERVER_STAGE_IDENTITY    1u
#define AIMEE_SERVER_EVENT_OTEL_EXPORT 12802u
#define AIMEE_SERVER_STAGE_OTEL_EXPORT 2u
#endif
