#include "tests/support/test_suite_runner.h"

int test_git_verify_select_main(void);
int test_git_verify_contract_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_git_verify_select", test_git_verify_select_main},
       {"test_git_verify_contract", test_git_verify_contract_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
