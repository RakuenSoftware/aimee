#include "tests/support/test_suite_runner.h"

int test_learning_memory_transport_main(void);
int test_module_source_ref_main(void);
int test_kb_rules_transport_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_learning_memory_transport", test_learning_memory_transport_main},
       {"test_module_source_ref", test_module_source_ref_main},
       {"test_kb_rules_transport", test_kb_rules_transport_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
