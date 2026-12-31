/* kb_admin_cmds.h: operator/admin CLI subcommands split out of kb_main.c. */
#ifndef AIMEE_KB_ADMIN_CMDS_H
#define AIMEE_KB_ADMIN_CMDS_H 1

int kb_cmd_tenancy_init_kb_store(void);
int kb_cmd_managed_server_identity(int argc, char **argv);
int kb_cmd_spend(int argc, char **argv);
int kb_cmd_budget(int argc, char **argv);
int kb_cmd_rate(int argc, char **argv);
int kb_cmd_telemetry(int argc, char **argv);
int kb_cmd_tenancy(int argc, char **argv);

#endif /* AIMEE_KB_ADMIN_CMDS_H */
