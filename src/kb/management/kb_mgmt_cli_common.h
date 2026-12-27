#ifndef AIMEE_KB_MGMT_CLI_COMMON_H
#define AIMEE_KB_MGMT_CLI_COMMON_H

#include <stdint.h>

int kb_mgmt_cli_root_owned_fixed_file(const char *path, int executable);
int kb_mgmt_cli_silence_stderr(int *saved);
int kb_mgmt_cli_restore_stderr(int *saved);
int kb_mgmt_cli_public_identity_digest(const char *path, uint8_t digest[32]);

#endif /* AIMEE_KB_MGMT_CLI_COMMON_H */
