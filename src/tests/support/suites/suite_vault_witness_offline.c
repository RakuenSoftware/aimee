#include "tests/support/test_suite_runner.h"

int test_vault_witness_offline_main(void);
int test_witness_offline_fuzz_main(void);
int test_witness_tamper_scenarios_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_vault_witness_offline", test_vault_witness_offline_main},
       {"test_witness_offline_fuzz", test_witness_offline_fuzz_main},
       {"test_witness_tamper_scenarios", test_witness_tamper_scenarios_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
