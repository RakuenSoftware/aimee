#include "tests/support/test_suite_runner.h"

int test_web_read_spans_main(void);
int test_web_search_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_web_read_spans", test_web_read_spans_main},
       {"test_web_search", test_web_search_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
