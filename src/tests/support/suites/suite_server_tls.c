#include "tests/support/test_suite_runner.h"

int test_server_tls_init_cause_main(void);
int test_server_management_tls_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_server_tls_init_cause", test_server_tls_init_cause_main},
       {"test_server_management_tls", test_server_management_tls_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
