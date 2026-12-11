#include "tests/support/test_suite_runner.h"

int test_graph_scoring_main(void);
int test_extractors_extra_main(void);
int test_decision_log_main(void);
int test_collab_rules_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_graph_scoring", test_graph_scoring_main},
       {"test_extractors_extra", test_extractors_extra_main},
       {"test_decision_log", test_decision_log_main},
       {"test_collab_rules", test_collab_rules_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
