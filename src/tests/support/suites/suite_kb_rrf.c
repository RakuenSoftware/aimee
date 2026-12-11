#include "tests/support/test_suite_runner.h"

int test_kb_rrf_main(void);
int test_kb_rrf_purity_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_kb_rrf", test_kb_rrf_main},
       {"test_kb_rrf_purity", test_kb_rrf_purity_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
