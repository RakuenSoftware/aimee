#include "tests/support/test_suite_runner.h"

int test_vault_seam_main(void);
int test_vault_local_status_main(void);
int test_vault_maintenance_guard_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_vault_seam", test_vault_seam_main},
       {"test_vault_local_status", test_vault_local_status_main},
       {"test_vault_maintenance_guard", test_vault_maintenance_guard_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
