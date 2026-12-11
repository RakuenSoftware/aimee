#include "tests/support/test_suite_runner.h"

int test_delegate_backend_main(void);
int test_delegate_backend_docker_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_delegate_backend", test_delegate_backend_main},
       {"test_delegate_backend_docker", test_delegate_backend_docker_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
