/* embedded_main.c: single-binary multicall entrypoint for aimee-embedded.
 *
 * Embeds BOTH aimee-server and the full thin client (aimee) into one native
 * Linux executable so local Linux installs (e.g. SmoothLLM) ship a single
 * binary with zero HTTPS/TLS/mTLS ceremony on the same host:
 *
 *   - argv[0] basename "aimee"        -> embedded thin client (local UDS default)
 *   - argv[0] basename "aimee-server" -> embedded server daemon
 *   - aimee-embedded server [...]     -> embedded server daemon
 *   - aimee-embedded cli [...]        -> embedded thin client (local UDS default)
 *   - aimee-embedded [--server-flag]  -> embedded server daemon
 *   - aimee-embedded <cli-cmd> [...]  -> embedded thin client (local UDS default)
 *   - aimee-embedded                  -> embedded server daemon
 */
#include "aimee.h"
#include "cli_v1_routes.h"
#include "server.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

extern int aimee_embedded_server_main(int argc, char **argv);
extern int aimee_embedded_cli_main(int argc, char **argv);

static const char *embedded_prog_basename(const char *argv0)
{
   if (!argv0 || !argv0[0])
      return "aimee-embedded";
   const char *slash = strrchr(argv0, '/');
   return slash ? slash + 1 : argv0;
}

static int path_exists(const char *path)
{
   struct stat st;
   return path && path[0] && stat(path, &st) == 0;
}

/* Resolve the co-located aimee-http.sock path for same-box thin-client calls.
 * When an embedded node is explicitly hooked up to a full-fat upstream server
 * via AIMEE_UPSTREAM_PROFILE_DIR (with a readable remote.conf) and the caller
 * did not specify AIMEE_HOME, align CLI traffic with that upstream profile so
 * CLI, runtime-web, and aimee-native share one authority instead of split-braining.
 * Explicit remote overrides (--server, AIMEE_SERVER_URL, AIMEE_API_ENDPOINT,
 * remote.conf) still take precedence inside cli_v1_client_endpoint(). */
static void configure_embedded_uds(void)
{
   const char *home = getenv("AIMEE_HOME");
   if (!home || !home[0])
   {
      const char *upstream_profile = getenv("AIMEE_UPSTREAM_PROFILE_DIR");
      if (upstream_profile && upstream_profile[0])
      {
         char rc_path[512];
         int rn = snprintf(rc_path, sizeof(rc_path), "%s/remote.conf", upstream_profile);
         if (rn > 0 && (size_t)rn < sizeof(rc_path) && access(rc_path, R_OK) == 0)
            setenv("AIMEE_HOME", upstream_profile, 0);
      }
   }

   const char *explicit_sock = getenv("AIMEE_EMBEDDED_SOCKET");
   if (explicit_sock && explicit_sock[0])
   {
      cli_v1_set_embedded_uds(explicit_sock);
      return;
   }

   char home_sock[512] = "";
   home = getenv("AIMEE_HOME");
   if (home && home[0])
   {
      int n = snprintf(home_sock, sizeof(home_sock), "%s/aimee-http.sock", home);
      if (n > 0 && (size_t)n < sizeof(home_sock) && path_exists(home_sock))
      {
         cli_v1_set_embedded_uds(home_sock);
         return;
      }
   }

   static const char default_embedded_sock[] = "/var/lib/aimee/aimee-http.sock";
   if (path_exists(default_embedded_sock))
   {
      cli_v1_set_embedded_uds(default_embedded_sock);
      return;
   }

   if (home_sock[0])
      cli_v1_set_embedded_uds(home_sock);
   else
      cli_v1_set_embedded_uds(default_embedded_sock);
}

static int is_cli_global_flag(const char *arg)
{
   if (!arg || arg[0] != '-')
      return 0;
   return strcmp(arg, "--json") == 0 || strcmp(arg, "--debug") == 0 ||
          strcmp(arg, "--advanced") == 0 || strcmp(arg, "--server") == 0 ||
          strncmp(arg, "--server=", 9) == 0 || strncmp(arg, "--server-token=", 15) == 0 ||
          strcmp(arg, "--profile") == 0 || strncmp(arg, "--profile=", 10) == 0 ||
          strcmp(arg, "-p") == 0 || strncmp(arg, "--fields=", 9) == 0;
}

static void print_embedded_usage(void)
{
   fprintf(stdout,
           "Usage:\n"
           "  aimee-embedded [server-options]       Start the embedded aimee-server daemon\n"
           "  aimee-embedded server [options]       Explicitly run embedded server mode\n"
           "  aimee-embedded cli [args...]          Run the embedded thin client over local UDS\n"
           "  aimee-embedded <command> [args...]    Shorthand for embedded thin-client commands\n"
           "\n"
           "Symlink dispatch (busybox-style):\n"
           "  aimee [args...]                       Embedded thin client (direct local UDS)\n"
           "  aimee-server [options]                Embedded server daemon\n"
           "\n"
           "Same-box communication defaults directly to the local Unix domain socket\n"
           "($AIMEE_EMBEDDED_SOCKET, $AIMEE_HOME/aimee-http.sock, or\n"
           "/var/lib/aimee/aimee-http.sock) with no HTTPS/TLS required.\n"
           "Explicit --server / AIMEE_SERVER_URL / remote.conf still route remotely.\n");
}

int main(int argc, char **argv)
{
   const char *prog = embedded_prog_basename(argc > 0 ? argv[0] : NULL);

   if (strcmp(prog, "aimee") == 0)
   {
      configure_embedded_uds();
      return aimee_embedded_cli_main(argc, argv);
   }

   if (strcmp(prog, "aimee-server") == 0)
      return aimee_embedded_server_main(argc, argv);

   if (argc <= 1)
      return aimee_embedded_server_main(argc, argv);

   if (strcmp(argv[1], "server") == 0)
   {
      argv[1] = (char *)"aimee-server";
      return aimee_embedded_server_main(argc - 1, argv + 1);
   }

   if (strcmp(argv[1], "cli") == 0)
   {
      argv[1] = (char *)"aimee";
      configure_embedded_uds();
      return aimee_embedded_cli_main(argc - 1, argv + 1);
   }

   if (strcmp(argv[1], "--version") == 0 || strcmp(argv[1], "-v") == 0)
   {
      fprintf(stdout, "aimee-embedded %s (server + thin-client, protocol %d)\n", AIMEE_VERSION,
              SERVER_PROTOCOL_VERSION);
      return 0;
   }

   if (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0)
   {
      print_embedded_usage();
      return 0;
   }

   if (argv[1][0] == '-' && !is_cli_global_flag(argv[1]))
      return aimee_embedded_server_main(argc, argv);

   configure_embedded_uds();
   return aimee_embedded_cli_main(argc, argv);
}
