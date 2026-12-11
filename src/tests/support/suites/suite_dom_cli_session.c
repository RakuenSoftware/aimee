#include "tests/support/test_suite_runner.h"

int test_cli_session_main(void);
int test_cli_session_pty_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_cli_session", test_cli_session_main},
       {"test_cli_session_pty", test_cli_session_pty_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
