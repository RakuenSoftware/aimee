#include "tests/support/test_suite_runner.h"

int test_learning_attribution_main(void);
int test_learning_eval_synthesis_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_learning_attribution", test_learning_attribution_main},
       {"test_learning_eval_synthesis", test_learning_eval_synthesis_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
