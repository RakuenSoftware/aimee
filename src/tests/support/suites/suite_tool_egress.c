#include "tests/support/test_suite_runner.h"

int test_tool_egress_main(void);
int test_wfe_native_gate_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_tool_egress", test_tool_egress_main},
       {"test_wfe_native_gate", test_wfe_native_gate_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
