#ifndef AIMEE_TLS_BUF_H
#define AIMEE_TLS_BUF_H

#include <stddef.h>

/* Thread-local reusable scratch buffer for large upper-bound IPC/module
 * replies (1-24 MiB) so hot paths do not trigger mmap/munmap + cross-core TLB
 * shootdowns on every small reply.
 *
 * When a call actually touches more than AIMEE_TLS_BUF_RSS_RELEASE_THRESHOLD
 * bytes of physical pages, releasing the buffer frees it back to the OS so
 * steady-state RSS stays minimal. pthread_key_t ensures clean free on thread
 * exit for LSan/ASan.
 *
 * Re-entrant nested calls on the same thread automatically fall back to a
 * plain heap allocation (returned with *slot_out == NULL) and are freed on
 * release. */

typedef struct aimee_tls_buf_slot aimee_tls_buf_slot_t;

void *aimee_tls_buf_acquire(size_t need, aimee_tls_buf_slot_t **slot_out);
void aimee_tls_buf_release(aimee_tls_buf_slot_t *slot, void *buf, size_t touched);

#endif /* AIMEE_TLS_BUF_H */
