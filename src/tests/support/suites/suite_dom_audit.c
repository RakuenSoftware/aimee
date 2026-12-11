#include "tests/support/test_suite_runner.h"

int test_audit_action_main(void);
int test_audit_ledger_main(void);
int test_audit_worm_chain_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_audit_action", test_audit_action_main},
       {"test_audit_ledger", test_audit_ledger_main},
       {"test_audit_worm_chain", test_audit_worm_chain_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
