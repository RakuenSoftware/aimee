#include "tests/support/test_suite_runner.h"

int test_kb_ingest_format_main(void);
int test_kb_ingest_worker_cap_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_kb_ingest_format", test_kb_ingest_format_main},
       {"test_kb_ingest_worker_cap", test_kb_ingest_worker_cap_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
