#include "tests/support/test_suite_runner.h"

int test_kb_vault_activation_latch_main(void);
int test_kb_vault_tpm_runtime_lock_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_kb_vault_activation_latch", test_kb_vault_activation_latch_main},
       {"test_kb_vault_tpm_runtime_lock", test_kb_vault_tpm_runtime_lock_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
