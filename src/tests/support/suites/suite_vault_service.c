#include "tests/support/test_suite_runner.h"

int test_vault_service_main(void);
int test_vault_local_use_main(void);
int test_vault_master_rotate_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_vault_service", test_vault_service_main},
       {"test_vault_local_use", test_vault_local_use_main},
       {"test_vault_master_rotate", test_vault_master_rotate_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
