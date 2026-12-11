#include "tests/support/test_suite_runner.h"

int test_gw_orch_delegates_main(void);
int test_gw_orch_workflows_main(void);
int test_gw_orchestration_seam_main(void);
int test_gw_response_registry_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_gw_orch_delegates", test_gw_orch_delegates_main},
       {"test_gw_orch_workflows", test_gw_orch_workflows_main},
       {"test_gw_orchestration_seam", test_gw_orchestration_seam_main},
       {"test_gw_response_registry", test_gw_response_registry_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
