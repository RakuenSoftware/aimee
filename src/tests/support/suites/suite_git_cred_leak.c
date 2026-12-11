#include "tests/support/test_suite_runner.h"

int test_git_cred_inject_main(void);
int test_webchat_git_leak_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_git_cred_inject", test_git_cred_inject_main},
       {"test_webchat_git_leak", test_webchat_git_leak_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
