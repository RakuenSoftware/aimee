#include "tests/support/test_suite_runner.h"

int test_bus_audit_durability_main(void);
int test_bus_audit_replay_main(void);
int test_bus_audit_retention_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_bus_audit_durability", test_bus_audit_durability_main},
       {"test_bus_audit_replay", test_bus_audit_replay_main},
       {"test_bus_audit_retention", test_bus_audit_retention_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
