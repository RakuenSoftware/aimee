#include "tests/support/test_suite_runner.h"

int test_model_registry_main(void);
int test_agent_tier_lint_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_model_registry", test_model_registry_main},
       {"test_agent_tier_lint", test_agent_tier_lint_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
