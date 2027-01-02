/* cli_local_cmds.h: local-only CLI subcommands (clean, session brief,
 * claude-proxy) split from cli_main.c. */
#ifndef AIMEE_CLI_LOCAL_CMDS_H
#define AIMEE_CLI_LOCAL_CMDS_H 1

int cli_clean(int argc, char **argv);
int client_session_brief(int argc, char **argv);
int cli_claude_proxy(int argc, char **argv);

#endif /* AIMEE_CLI_LOCAL_CMDS_H */
