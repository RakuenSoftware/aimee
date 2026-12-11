#include "tests/support/test_suite_runner.h"

int test_vault_seal_main(void);
int test_vault_tpm2_stub_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_vault_seal", test_vault_seal_main},
       {"test_vault_tpm2_stub", test_vault_tpm2_stub_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
