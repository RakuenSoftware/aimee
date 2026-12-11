#include "tests/support/test_suite_runner.h"

int test_ir_request_codec_main(void);
int test_ir_session_event_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_ir_request_codec", test_ir_request_codec_main},
       {"test_ir_session_event", test_ir_session_event_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
