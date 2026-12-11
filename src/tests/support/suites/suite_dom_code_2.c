#include "tests/support/test_suite_runner.h"

int test_code_index_ops_main(void);
int test_code_project_lifecycle_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_code_index_ops", test_code_index_ops_main},
       {"test_code_project_lifecycle", test_code_project_lifecycle_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
