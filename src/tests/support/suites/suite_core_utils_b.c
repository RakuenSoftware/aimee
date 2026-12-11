#include "tests/support/test_suite_runner.h"

int test_cli_transcript_archive_main(void);
int test_governance_bus_bridge_main(void);
int test_mirror_sync_wire_main(void);
int test_embed_result_main(void);
int test_deploy_apply_main(void);
int test_session_start_util_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_cli_transcript_archive", test_cli_transcript_archive_main},
       {"test_governance_bus_bridge", test_governance_bus_bridge_main},
       {"test_mirror_sync_wire", test_mirror_sync_wire_main},
       {"test_embed_result", test_embed_result_main},
       {"test_deploy_apply", test_deploy_apply_main},
       {"test_session_start_util", test_session_start_util_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
