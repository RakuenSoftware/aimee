#include "tests/support/test_suite_runner.h"

int test_kb_mgmt_endpoint_main(void);
int test_kb_mgmt_jwks_publication_main(void);
int test_kb_mgmt_status_main(void);
int test_kb_mgmt_status_authority_main(void);
int test_kb_mgmt_status_client_main(void);
int test_kb_mgmt_status_listener_main(void);
int test_kb_mgmt_token_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_kb_mgmt_endpoint", test_kb_mgmt_endpoint_main},
       {"test_kb_mgmt_jwks_publication", test_kb_mgmt_jwks_publication_main},
       {"test_kb_mgmt_status", test_kb_mgmt_status_main},
       {"test_kb_mgmt_status_authority", test_kb_mgmt_status_authority_main},
       {"test_kb_mgmt_status_client", test_kb_mgmt_status_client_main},
       {"test_kb_mgmt_status_listener", test_kb_mgmt_status_listener_main},
       {"test_kb_mgmt_token", test_kb_mgmt_token_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
