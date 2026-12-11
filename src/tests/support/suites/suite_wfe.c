#include "tests/support/test_suite_runner.h"

int test_workflow_main(void);
int test_wfe_gate_reject_main(void);
int test_wfe_sliced_build_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_workflow", test_workflow_main},
       {"test_wfe_gate_reject", test_wfe_gate_reject_main},
       {"test_wfe_sliced_build", test_wfe_sliced_build_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
