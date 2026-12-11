#include "tests/support/test_suite_runner.h"

int test_cli_index_worktree_main(void);
int test_cli_v1_poll_deadline_main(void);
int test_cli_v1_subcommands_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_cli_index_worktree", test_cli_index_worktree_main},
       {"test_cli_v1_poll_deadline", test_cli_v1_poll_deadline_main},
       {"test_cli_v1_subcommands", test_cli_v1_subcommands_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
