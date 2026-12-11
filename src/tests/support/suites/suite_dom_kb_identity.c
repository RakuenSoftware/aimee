#include "tests/support/test_suite_runner.h"

int test_kb_identity_main(void);
int test_kb_identity_token_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_kb_identity", test_kb_identity_main},
       {"test_kb_identity_token", test_kb_identity_token_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
