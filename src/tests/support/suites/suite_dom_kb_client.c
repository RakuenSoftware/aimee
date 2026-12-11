#include "tests/support/test_suite_runner.h"

int test_kb_client_cache_main(void);
int test_kb_client_docs_main(void);
int test_kb_client_index_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_kb_client_cache", test_kb_client_cache_main},
       {"test_kb_client_docs", test_kb_client_docs_main},
       {"test_kb_client_index", test_kb_client_index_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
