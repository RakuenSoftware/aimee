#include "tests/support/test_suite_runner.h"

int test_session_compact_main(void);
int test_session_compact_focused_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_session_compact", test_session_compact_main},
       {"test_session_compact_focused", test_session_compact_focused_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
