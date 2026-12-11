#include "tests/support/test_suite_runner.h"

int test_corpus_jobs_main(void);
int test_corpus_terms_gaps_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_corpus_jobs", test_corpus_jobs_main},
       {"test_corpus_terms_gaps", test_corpus_terms_gaps_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
