#ifndef DEC_SERVER_MEMORY_DEGRADED_H
#define DEC_SERVER_MEMORY_DEGRADED_H 1

#include <stddef.h>
#include <time.h>

/* Runtime memory-module availability state observed on the ingress path.
 * When the memory module is offline/unavailable, execution degrades gracefully
 * without memory injection and surfaces an alert on the dashboard until memory
 * recovers. */
void ingress_preinject_note_memory_degraded(const char *reason);
void ingress_preinject_clear_memory_degraded(void);
int ingress_preinject_memory_degraded(char *reason_buf, size_t cap, time_t *since_out);

#endif /* DEC_SERVER_MEMORY_DEGRADED_H */
