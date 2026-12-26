/* result_helpers.h: shared write_result/read_result helpers for DB1 client families. */
#ifndef AIMEE_DB1_CLIENT_RESULT_HELPERS_H
#define AIMEE_DB1_CLIENT_RESULT_HELPERS_H

#include "db1_module_api.h"

/* A write answers 0 or -1; the store either took it or it did not. */
static inline int write_result(int status)
{
   return status == (int)AIMEE_DB1_STATUS_OK ? 0 : -1;
}

/* A read answers found(1) / not-found(0) / error(-1), matching the direct
 * implementation and what its callers branch on. */
static inline int read_result(int status, const char *value_out)
{
   if (status == (int)AIMEE_DB1_STATUS_OK)
      return (value_out && value_out[0]) ? 1 : 0;
   if (status == (int)AIMEE_DB1_STATUS_MISSING)
      return 0;
   return -1;
}

#endif /* AIMEE_DB1_CLIENT_RESULT_HELPERS_H */
