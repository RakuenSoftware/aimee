#include "tests/support/test_suite_runner.h"

int test_roundtable_pipeline_eval_main(void);
int test_roundtable_preset_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_roundtable_pipeline_eval", test_roundtable_pipeline_eval_main},
       {"test_roundtable_preset", test_roundtable_preset_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
