#include "tests/support/test_suite_runner.h"

int test_server_mgmt_endpoint_main(void);
int test_server_mgmt_read_main(void);
int test_server_mgmt_read_endpoint_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_server_mgmt_endpoint", test_server_mgmt_endpoint_main},
       {"test_server_mgmt_read", test_server_mgmt_read_main},
       {"test_server_mgmt_read_endpoint", test_server_mgmt_read_endpoint_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
