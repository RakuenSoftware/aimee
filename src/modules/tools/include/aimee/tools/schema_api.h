#ifndef AIMEE_TOOLS_SCHEMA_API_H
#define AIMEE_TOOLS_SCHEMA_API_H

/* Stage 5: provider-specific JSON tool schema sanitization served by the Go
 * tools module. Stage 6: tool argument alias resolution and schema-driven
 * coercion. Kept in a dedicated header so module_api.h stays byte-identical
 * for the prebuilt memory bundle fingerprint. */
#define AIMEE_TOOLS_EVENT_SCHEMA_SANITIZE   6917u
#define AIMEE_TOOLS_STAGE_SCHEMA_SANITIZE   5u
#define AIMEE_TOOLS_EVENT_ARGS_CANONICALIZE 6918u
#define AIMEE_TOOLS_STAGE_ARGS_CANONICALIZE 6u

#endif
