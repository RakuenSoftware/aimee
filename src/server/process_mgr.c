/* process_mgr.c: thin compatibility shim forwarding to ouroboros-platform proc_mgr. */
#include "process_mgr.h"

#include <ouroboros/platform/proc_mgr.h>

int proc_start(const char *command, const char *cwd, char *errbuf, size_t errbuf_size)
{
   return ouro_proc_start(command, cwd, errbuf, errbuf_size);
}

int proc_get_output(int id, int tail_lines, char *out, size_t out_size)
{
   return ouro_proc_get_output(id, tail_lines, out, out_size);
}

int proc_kill(int id)
{
   return ouro_proc_kill(id);
}

int proc_list(char *out, size_t out_size)
{
   return ouro_proc_list(out, out_size);
}

void proc_cleanup_all(void)
{
   ouro_proc_cleanup_all();
}
