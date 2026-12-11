#include "tests/support/test_suite_runner.h"

int test_curator_custom_stages_main(void);
int test_curator_pipeline_sched_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_curator_custom_stages", test_curator_custom_stages_main},
       {"test_curator_pipeline_sched", test_curator_pipeline_sched_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
