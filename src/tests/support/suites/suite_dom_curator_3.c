#include "tests/support/test_suite_runner.h"

int test_curator_queue_main(void);
int test_curator_synthesize_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_curator_queue", test_curator_queue_main},
       {"test_curator_synthesize", test_curator_synthesize_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
