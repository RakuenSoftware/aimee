/* process_mgr.h: background process management API forwarded to ouroboros-platform */
#ifndef PROCESS_MGR_H
#define PROCESS_MGR_H 1

#include <ouroboros/platform/proc_mgr.h>
#include <stddef.h>

#define PROC_MAX_CONCURRENT    5
#define PROC_OUTPUT_RING_LINES 500
#define PROC_MAX_LINE_LEN      1024

static inline int proc_start(const char *command, const char *cwd, char *errbuf, size_t errbuf_size)
{
   return ouro_proc_start(command, cwd, errbuf, errbuf_size);
}

static inline int proc_get_output(int id, int tail_lines, char *out, size_t out_size)
{
   return ouro_proc_get_output(id, tail_lines, out, out_size);
}

static inline int proc_kill(int id)
{
   return ouro_proc_kill(id);
}

static inline int proc_list(char *out, size_t out_size)
{
   return ouro_proc_list(out, out_size);
}

static inline void proc_cleanup_all(void)
{
   ouro_proc_cleanup_all();
}

#endif /* PROCESS_MGR_H */
