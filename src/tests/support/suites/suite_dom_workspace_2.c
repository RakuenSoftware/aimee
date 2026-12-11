#include "tests/support/test_suite_runner.h"

int test_workspace_add_noscan_main(void);
int test_workspace_client_base_main(void);
int test_workspace_manifest_main(void);
int test_workspace_provider_container_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_workspace_add_noscan", test_workspace_add_noscan_main},
       {"test_workspace_client_base", test_workspace_client_base_main},
       {"test_workspace_manifest", test_workspace_manifest_main},
       {"test_workspace_provider_container", test_workspace_provider_container_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
