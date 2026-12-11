#include "tests/support/test_suite_runner.h"

int test_tool_args_coerce_main(void);
int test_tool_output_cap_main(void);
int test_tool_schema_sanitizer_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_tool_args_coerce", test_tool_args_coerce_main},
       {"test_tool_output_cap", test_tool_output_cap_main},
       {"test_tool_schema_sanitizer", test_tool_schema_sanitizer_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
