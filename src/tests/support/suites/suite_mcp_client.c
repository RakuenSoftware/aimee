#include "tests/support/test_suite_runner.h"

int test_mcp_client_main(void);
int test_mcp_client_sse_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_mcp_client", test_mcp_client_main},
       {"test_mcp_client_sse", test_mcp_client_sse_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
