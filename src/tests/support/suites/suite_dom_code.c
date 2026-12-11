#include "tests/support/test_suite_runner.h"

int test_code_audit_main(void);
int test_code_audit_graph_main(void);
int test_code_match_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_code_audit", test_code_audit_main},
       {"test_code_audit_graph", test_code_audit_graph_main},
       {"test_code_match", test_code_match_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
