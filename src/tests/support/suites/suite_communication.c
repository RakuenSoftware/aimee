#include "tests/support/test_suite_runner.h"

int test_communication_main(void);
int test_core_connect_budget_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_communication", test_communication_main},
       {"test_core_connect_budget", test_core_connect_budget_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
