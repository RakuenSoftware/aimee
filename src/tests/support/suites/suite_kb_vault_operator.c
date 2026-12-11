#include "tests/support/test_suite_runner.h"

int test_kb_vault_operator_status_main(void);
int test_kb_vault_operator_mutation_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_kb_vault_operator_status", test_kb_vault_operator_status_main},
       {"test_kb_vault_operator_mutation", test_kb_vault_operator_mutation_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
