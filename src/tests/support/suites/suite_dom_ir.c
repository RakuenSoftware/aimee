#include "tests/support/test_suite_runner.h"

int test_ir_legacy_parity_main(void);
int test_ir_crossproto_egress_main(void);
int test_ir_shadow_response_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_ir_legacy_parity", test_ir_legacy_parity_main},
       {"test_ir_crossproto_egress", test_ir_crossproto_egress_main},
       {"test_ir_shadow_response", test_ir_shadow_response_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
