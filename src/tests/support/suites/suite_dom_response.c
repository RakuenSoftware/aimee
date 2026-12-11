#include "tests/support/test_suite_runner.h"

int test_response_completion_stage_main(void);
int test_response_dedup_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_response_completion_stage", test_response_completion_stage_main},
       {"test_response_dedup", test_response_dedup_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
