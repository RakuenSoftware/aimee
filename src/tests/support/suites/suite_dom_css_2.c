#include "tests/support/test_suite_runner.h"

int test_css_analyze_main(void);
int test_css_render_oracle_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_css_analyze", test_css_analyze_main},
       {"test_css_render_oracle", test_css_render_oracle_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
