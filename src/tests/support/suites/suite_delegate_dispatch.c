#include "tests/support/test_suite_runner.h"

int test_delegate_handoff_main(void);
int test_delegate_dispatch_reliability_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_delegate_handoff", test_delegate_handoff_main},
       {"test_delegate_dispatch_reliability", test_delegate_dispatch_reliability_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
