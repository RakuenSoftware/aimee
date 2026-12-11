#include "tests/support/test_suite_runner.h"

int test_workspace_add_idempotent_main(void);
int test_workspace_prune_dead_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_workspace_add_idempotent", test_workspace_add_idempotent_main},
       {"test_workspace_prune_dead", test_workspace_prune_dead_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
