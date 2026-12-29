#ifndef AIMEE_LSP_BRIDGE_H
#define AIMEE_LSP_BRIDGE_H

#include <stddef.h>
#include <stdint.h>

typedef int (*lsp_bridge_call_fn)(const uint8_t *req, size_t req_len, uint8_t *resp,
                                  size_t resp_cap, size_t *resp_len);
void lsp_register_bridge_provider(lsp_bridge_call_fn fn);

#endif /* AIMEE_LSP_BRIDGE_H */
