#include "tests/support/test_suite_runner.h"

int test_vault_kek_cache_main(void);
int test_vault_kek_check_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_vault_kek_cache", test_vault_kek_cache_main},
       {"test_vault_kek_check", test_vault_kek_check_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
