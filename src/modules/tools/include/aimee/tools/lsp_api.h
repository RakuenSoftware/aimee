#ifndef AIMEE_TOOLS_LSP_API_H
#define AIMEE_TOOLS_LSP_API_H

/* Stage 3: JSON-RPC LSP bridge served by the Go tools module.
 * Kept in a dedicated header so module_api.h stays byte-identical for the
 * prebuilt memory bundle fingerprint. */
#define AIMEE_TOOLS_EVENT_LSP_BRIDGE 6915u
#define AIMEE_TOOLS_STAGE_LSP_BRIDGE 3u

#endif
