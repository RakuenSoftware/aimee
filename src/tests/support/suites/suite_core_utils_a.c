#include "tests/support/test_suite_runner.h"

int test_audit_action_log_main(void);
int test_memory_lanes_main(void);
int test_log_main(void);
int test_provider_catalog_main(void);
int test_client_integrations_main(void);
int test_cmd_session_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_audit_action_log", test_audit_action_log_main},
       {"test_memory_lanes", test_memory_lanes_main},
       {"test_log", test_log_main},
       {"test_provider_catalog", test_provider_catalog_main},
       {"test_client_integrations", test_client_integrations_main},
       {"test_cmd_session", test_cmd_session_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
