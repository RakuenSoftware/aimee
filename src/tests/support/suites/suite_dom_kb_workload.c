#include "tests/support/test_suite_runner.h"

int test_kb_workload_helper_posix_main(void);
int test_kb_workload_jwt_main(void);
int test_kb_workload_proof_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_kb_workload_helper_posix", test_kb_workload_helper_posix_main},
       {"test_kb_workload_jwt", test_kb_workload_jwt_main},
       {"test_kb_workload_proof", test_kb_workload_proof_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
