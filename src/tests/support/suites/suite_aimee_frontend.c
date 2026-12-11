#include "tests/support/test_suite_runner.h"

int test_aimee_frontend_main(void);
int test_aimee_tool_choice_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_aimee_frontend", test_aimee_frontend_main},
       {"test_aimee_tool_choice", test_aimee_tool_choice_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
