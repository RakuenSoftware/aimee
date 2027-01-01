/* kb_graph_internal.h: private helpers shared by kb_graph_*.c translation units. */
#ifndef KB_GRAPH_INTERNAL_H
#define KB_GRAPH_INTERNAL_H

#include "kb_graph_analytics.h"

#include <string.h>

static inline int kb_graph_str_cmp(const void *a, const void *b)
{
   return strcmp((const char *)a, (const char *)b);
}

/* Binary search for `name` in lex-sorted names[] (n rows of KB_GRAPH_NODE_MAX
 * bytes). Returns its index or -1. Names are unique + sorted, so this maps an
 * edge endpoint to its node index deterministically. */
static inline int kb_graph_index_of(const char (*names)[KB_GRAPH_NODE_MAX], int n, const char *name)
{
   int lo = 0, hi = n - 1;
   while (lo <= hi)
   {
      int mid = lo + (hi - lo) / 2;
      int c = strcmp(names[mid], name);
      if (c == 0)
         return mid;
      if (c < 0)
         lo = mid + 1;
      else
         hi = mid - 1;
   }
   return -1;
}

#endif /* KB_GRAPH_INTERNAL_H */
