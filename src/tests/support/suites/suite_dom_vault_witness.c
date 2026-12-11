#include "tests/support/test_suite_runner.h"

int test_vault_witness_checkpoint_main(void);
int test_vault_witness_export_main(void);
int test_vault_witness_merkle_main(void);
int test_vault_witness_proof_main(void);
int test_vault_witness_record_main(void);
int test_vault_witness_signer_main(void);
int test_vault_witness_verify_main(void);

int main(void)
{
   const aimee_subtest_t subtests[] = {
       {"test_vault_witness_checkpoint", test_vault_witness_checkpoint_main},
       {"test_vault_witness_export", test_vault_witness_export_main},
       {"test_vault_witness_merkle", test_vault_witness_merkle_main},
       {"test_vault_witness_proof", test_vault_witness_proof_main},
       {"test_vault_witness_record", test_vault_witness_record_main},
       {"test_vault_witness_signer", test_vault_witness_signer_main},
       {"test_vault_witness_verify", test_vault_witness_verify_main},
   };
   return aimee_run_subtests(subtests, sizeof(subtests) / sizeof(subtests[0]));
}
