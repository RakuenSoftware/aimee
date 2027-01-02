/* gemini_host_bridge.h: per-turn loopback MCP server forwarding agy tool calls
 * over aimee's workspace reverse channel to the caller's local host. */
#ifndef GEMINI_HOST_BRIDGE_H
#define GEMINI_HOST_BRIDGE_H

#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>

struct cJSON;

/* Optional custom transport hook (used by unit tests; NULL uses the live
 * workspace runner registry). Consumes `request`, returns 0 and sets *response
 * (caller owns) on success. */
typedef int (*gemini_host_transport_fn)(void *ctx, struct cJSON *request, struct cJSON **response);

/* Optional live progress callback invoked from the bridge thread whenever agy
 * runs a host tool (e.g. host_exec, host_read_file, host_write_file). */
typedef void (*gemini_host_progress_fn)(const char *line, void *ctx);

typedef struct
{
   int active;
   int listen_fd;
   unsigned port;
   volatile int stop;
   atomic_int in_flight;
   atomic_int channel_dead;
   pthread_t thread;
   pthread_mutex_t tx_mu;
   char runner_channel[129];
   char token[65];
   gemini_host_transport_fn transport;
   void *transport_ctx;
   gemini_host_progress_fn on_progress;
   void *progress_ctx;
} gemini_host_bridge_t;

/* Start a per-turn loopback MCP bridge bound to 127.0.0.1:0 forwarding to
 * `runner_channel`. Returns 0 on success, -1 if unavailable or failed. */
int gemini_host_bridge_start(const char *runner_channel, gemini_host_bridge_t *out);

/* Start with an explicit transport callback (for unit tests). */
int gemini_host_bridge_start_with_transport(const char *runner_channel,
                                            gemini_host_transport_fn transport, void *transport_ctx,
                                            gemini_host_bridge_t *out);

/* Write `<home>/.gemini/config/mcp_config.json` pointing agy at `bridge`.
 * Writes the created file path into `cfg_path_out` (if non-NULL).
 * Returns 0 on success, -1 on failure. */
int gemini_host_bridge_write_mcp_config(const gemini_host_bridge_t *bridge, const char *home,
                                        char *cfg_path_out, size_t cfg_path_cap);

/* Write `<vibe_home>/config.toml` pointing Mistral Vibe (`vibe`) at `bridge`
 * via streamable-http static bearer auth. Writes the created file path into
 * `cfg_path_out` (if non-NULL). Returns 0 on success, -1 on failure. */
int gemini_host_bridge_write_vibe_config(const gemini_host_bridge_t *bridge, const char *vibe_home,
                                         char *cfg_path_out, size_t cfg_path_cap);

/* Stop the loopback MCP bridge thread and close its listening socket. */
void gemini_host_bridge_stop(gemini_host_bridge_t *bridge);

#endif /* GEMINI_HOST_BRIDGE_H */
