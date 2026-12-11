#include "tests/support/test_suite_runner.h"

int test_cross_repo_acceptance_main(void);
int test_cross_repo_build_main(void);
int test_cross_repo_deps_orch_main(void);
int test_cross_repo_identity_main(void);
int test_cross_repo_review_main(void);
int test_cross_repo_route_main(void);
int test_cross_repo_stats_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_cross_repo_acceptance", test_cross_repo_acceptance_main},
       {"test_cross_repo_build", test_cross_repo_build_main},
       {"test_cross_repo_deps_orch", test_cross_repo_deps_orch_main},
       {"test_cross_repo_identity", test_cross_repo_identity_main},
       {"test_cross_repo_review", test_cross_repo_review_main},
       {"test_cross_repo_route", test_cross_repo_route_main},
       {"test_cross_repo_stats", test_cross_repo_stats_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
