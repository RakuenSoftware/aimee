#include "tests/support/test_suite_runner.h"

int test_aimee_converse_stream_main(void);
int test_aimee_backend_main(void);
int test_aimee_backend_bedrock_main(void);
int test_aimee_home_main(void);
int test_aimee_ir_main(void);
int test_aimee_ir_metrics_main(void);
int test_aimee_ir_rescue_main(void);
int test_aimee_ir_session_main(void);
int test_aimee_responses_stream_main(void);
int test_aimee_tls_pin_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_aimee_converse_stream", test_aimee_converse_stream_main},
       {"test_aimee_backend", test_aimee_backend_main},
       {"test_aimee_backend_bedrock", test_aimee_backend_bedrock_main},
       {"test_aimee_home", test_aimee_home_main},
       {"test_aimee_ir", test_aimee_ir_main},
       {"test_aimee_ir_metrics", test_aimee_ir_metrics_main},
       {"test_aimee_ir_rescue", test_aimee_ir_rescue_main},
       {"test_aimee_ir_session", test_aimee_ir_session_main},
       {"test_aimee_responses_stream", test_aimee_responses_stream_main},
       {"test_aimee_tls_pin", test_aimee_tls_pin_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
