#include "tests/support/test_suite_runner.h"

int test_curator_contradictions_main(void);
int test_curator_invalidate_main(void);
int test_curator_promote_main(void);
int test_curator_serve_main(void);
int test_curator_version_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_curator_contradictions", test_curator_contradictions_main},
       {"test_curator_invalidate", test_curator_invalidate_main},
       {"test_curator_promote", test_curator_promote_main},
       {"test_curator_serve", test_curator_serve_main},
       {"test_curator_version", test_curator_version_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
