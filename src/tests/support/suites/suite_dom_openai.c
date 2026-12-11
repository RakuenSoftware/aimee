#include "tests/support/test_suite_runner.h"

int test_openai_chat_policed_main(void);
int test_openai_runs_store_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_openai_chat_policed", test_openai_chat_policed_main},
       {"test_openai_runs_store", test_openai_runs_store_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
