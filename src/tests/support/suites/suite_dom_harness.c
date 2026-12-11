#include "tests/support/test_suite_runner.h"

int test_harness_memory_audit_main(void);
int test_harness_memory_scope_main(void);
int test_harness_memory_spill_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_harness_memory_audit", test_harness_memory_audit_main},
       {"test_harness_memory_scope", test_harness_memory_scope_main},
       {"test_harness_memory_spill", test_harness_memory_spill_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
