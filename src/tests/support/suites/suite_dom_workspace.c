#include "tests/support/test_suite_runner.h"

int test_workspace_handle_main(void);
int test_workspace_migration_main(void);
int test_workspace_mirror_main(void);
int test_workspace_provider_main(void);
int test_workspace_provider_detached_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_workspace_handle", test_workspace_handle_main},
       {"test_workspace_migration", test_workspace_migration_main},
       {"test_workspace_mirror", test_workspace_mirror_main},
       {"test_workspace_provider", test_workspace_provider_main},
       {"test_workspace_provider_detached", test_workspace_provider_detached_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
