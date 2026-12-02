#ifndef AIMEE_LOW_DISK_H
#define AIMEE_LOW_DISK_H
#include <stddef.h>

/* Minimum free space a server volume needs before audit evidence and workspace
 * mirrors can be written. */
#define AIMEE_MIN_FREE_BYTES (512ull * 1024ull * 1024ull)

/* Returns 1 when `path` sits on a volume with less than AIMEE_MIN_FREE_BYTES free
 * (or cannot be checked) and writes a one-line explanation naming the path and
 * the free space into out; 0 otherwise. Implemented in util.c. */
int aimee_low_disk_note(const char *path, char *out, size_t cap);

#endif /* AIMEE_LOW_DISK_H */
