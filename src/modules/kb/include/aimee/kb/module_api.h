/* Immutable kb composition identity. JSON request: {"operation":"identity"}.
 * Reply: {"version":1,"role":"kb","id":"<UUID>"}. No mutation operation. */
#ifndef AIMEE_KB_MODULE_API_H
#define AIMEE_KB_MODULE_API_H
#define AIMEE_KB_EVENT_IDENTITY           13057u
#define AIMEE_KB_STAGE_IDENTITY           1u
#define AIMEE_KB_EVENT_CSS_ANALYZE        13058u
#define AIMEE_KB_STAGE_CSS_ANALYZE        2u
#define AIMEE_KB_EVENT_CSS_RENDER_COMPARE 13059u
#define AIMEE_KB_STAGE_CSS_RENDER_COMPARE 3u
#define AIMEE_KB_EVENT_CODE_EXTRACT       13060u
#define AIMEE_KB_STAGE_CODE_EXTRACT       4u
#endif
