#include "tests/support/test_suite_runner.h"

int test_notes_main(void);
int test_file_ref_main(void);
int test_tool_validation_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_notes", test_notes_main},
       {"test_file_ref", test_file_ref_main},
       {"test_tool_validation", test_tool_validation_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
