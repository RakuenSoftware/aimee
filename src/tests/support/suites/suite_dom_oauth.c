#include "tests/support/test_suite_runner.h"

int test_oauth_reauth_main(void);
int test_oauth_refresh_diagnostics_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_oauth_reauth", test_oauth_reauth_main},
       {"test_oauth_refresh_diagnostics", test_oauth_refresh_diagnostics_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
