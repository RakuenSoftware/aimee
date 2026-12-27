/* Antigravity CLI (`agy -p`) provider adapter for Google OAuth / Gemini. */
#include "gemini_headless.h"
#include "provider_cli_adapter.h"

const provider_cli_adapter_t gemini_provider_cli_adapter = {
    .cli_kind = "gemini",
    .display_name = "Antigravity CLI (agy)",
    .execute = gemini_headless_run,
    .caps = {.max_context_tokens = 1000000,
             .supports_tool_use = 1,
             .proto_stability = PROVIDER_CLI_PROTO_STABLE,
             .write_confidence = 0.90f},
};
