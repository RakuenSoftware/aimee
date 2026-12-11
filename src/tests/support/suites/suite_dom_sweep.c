#include "tests/support/test_suite_runner.h"

int test_sweep_logic_main(void);
int test_sweep_parse_main(void);
int test_sweep_scope_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_sweep_logic", test_sweep_logic_main},
       {"test_sweep_parse", test_sweep_parse_main},
       {"test_sweep_scope", test_sweep_scope_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
