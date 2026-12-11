#include "tests/support/test_suite_runner.h"

int test_css_graph_main(void);
int test_css_insights_main(void);
int test_css_migration_main(void);
int test_css_render_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_css_graph", test_css_graph_main},
       {"test_css_insights", test_css_insights_main},
       {"test_css_migration", test_css_migration_main},
       {"test_css_render", test_css_render_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
