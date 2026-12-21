/* http_uds_client.c: minimal HTTP/1.1 client over aimee-server's /v1 UDS. */
#include "http_uds_client.h"
#include "aimee_home.h"
#include "cJSON.h"
#include "cli_client.h"
#include <ouroboros/connection/http1_server.h>
#include <stdio.h>
#include <stdlib.h>

#ifdef _WIN32
char *http_uds_request(const char *method, const char *path, const char *body, int *status_out)
{
   return ouro_http1_uds_request(NULL, method, path, body, status_out);
}

/* tokenize_for_search lives in text.c, which the thin client does not link. */
int tokenize_for_search(const char *text, char **out, int max_tokens)
{
   (void)text;
   (void)out;
   (void)max_tokens;
   return 0;
}
#else
char *http_uds_request(const char *method, const char *path, const char *body, int *status_out)
{
   char sock_path[512];
   snprintf(sock_path, sizeof(sock_path), "%s/aimee-http.sock", aimee_home());
   return ouro_http1_uds_request(sock_path, method, path, body, status_out);
}
#endif /* !_WIN32 */

char *cli_v1_path_request(const char *method, const char *path, const char *body, int *status_out)
{
   if (status_out)
      *status_out = 0;
   if (!cli_v1_has_remote_endpoint())
      return http_uds_request(method, path, body, status_out);

   char *endpoint = cli_v1_client_endpoint();
   if (!endpoint)
      return NULL;
   char *bearer = cli_v1_client_bearer();
   int status = 0;
   cJSON *resp = cli_http_request(endpoint, method, path, body, bearer, 30000, &status);
   free(endpoint);
   free(bearer);
   if (status_out)
      *status_out = status;
   if (!resp)
      return NULL;
   char *out = cJSON_PrintUnformatted(resp);
   cJSON_Delete(resp);
   return out;
}
