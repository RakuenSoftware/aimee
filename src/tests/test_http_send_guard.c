/* Exercise the real socket boundary, including nested owner HTTP requests. */
#include "agent_exec.h"
#include <arpa/inet.h>
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

typedef struct
{
   int listener;
   char url[128];
   pthread_t thread;
   atomic_int released;
   int guarded, refuse, acquired, release_count, write_status, delay_acquire;
   size_t received;
   int binary_response, chunked_response, binary_request;
   int truncated_chunked, truncated_fixed;
   const char *nested_url;
   const char *expected_headers;
   const char *expected_content_type, *expected_auth;
} peer_t;

static void *serve(void *opaque)
{
   peer_t *p = opaque;
   int fd = accept(p->listener, NULL, NULL);
   assert(fd >= 0);
   struct timeval timeout = {5, 0};
   assert(setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == 0);
   char request[65536] = {0};
   for (;;)
   {
      ssize_t n = recv(fd, request + p->received, sizeof(request) - p->received - 1, 0);
      assert(n >= 0);
      if (!n)
         break;
      p->received += (size_t)n;
      char *body = strstr(request, "\r\n\r\n");
      if (body && (p->binary_request ? p->received >= (size_t)(body + 4 - request) + 4
                                     : strstr(body, "\r\n\r\n{}") != NULL))
         break;
      assert(p->received < sizeof(request) - 1);
   }
   if (p->refuse)
      assert(p->received == 0);
   else
   {
      if (p->binary_request)
      {
         const char bytes[] = {'A', '\0', 'B', (char)0xff};
         char *body = strstr(request, "\r\n\r\n");
         assert(body && !memcmp(body + 4, bytes, sizeof(bytes)));
         assert(strstr(request, "\r\nContent-Length: 4\r\n"));
         if (p->expected_content_type)
            assert(strstr(request, p->expected_content_type));
         else
            assert(strstr(request, "\r\nContent-Type: application/octet-stream\r\n"));
         if (p->expected_auth)
         {
            const char *auth = strstr(request, p->expected_auth);
            assert(auth && !strncmp(auth + strlen(p->expected_auth), "\r\n", 2));
         }
      }
      else
         assert(strstr(request, "\r\n\r\n{}"));
      if (p->expected_headers)
         assert(strstr(request, "anthropic-beta: original,oauth-2025-04-20\r\n"));
      const char *ua = strstr(request, "\r\nUser-Agent: ");
      assert(ua && !strstr(ua + 2, "\r\nUser-Agent: "));
      if (p->expected_headers)
         assert(strstr(request, p->expected_headers) && !strstr(request, "User-Agent: aimee/1.0"));
      else
         assert(strstr(request, "User-Agent: aimee/1.0\r\n"));
      /* Do not answer until release: holding a guard through the response
       * would deadlock here and fail the bounded client timeout. */
      for (int i = 0; p->guarded && !atomic_load(&p->released) && i < 5000; ++i)
         usleep(1000);
      assert(!p->guarded || atomic_load(&p->released));
      const char *response = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\n{}";
      size_t response_length = strlen(response);
      if (p->truncated_chunked)
      {
         static const char cut_chunked[] =
             "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n"
             "5\r\nhel";
         response = cut_chunked;
         response_length = sizeof(cut_chunked) - 1;
      }
      else if (p->truncated_fixed)
      {
         static const char cut_fixed[] =
             "HTTP/1.1 200 OK\r\nContent-Length: 10\r\nConnection: close\r\n\r\nhel";
         response = cut_fixed;
         response_length = sizeof(cut_fixed) - 1;
      }
      else if (p->binary_response)
      {
         static const char fixed[] =
             "HTTP/1.1 200 OK\r\nContent-Length: 5\r\nConnection: close\r\n\r\n{}\0{}";
         static const char chunked[] =
             "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n"
             "5\r\n{}\0{}\r\n0\r\n\r\n";
         response = p->chunked_response ? chunked : fixed;
         response_length = p->chunked_response ? sizeof(chunked) - 1 : sizeof(fixed) - 1;
      }
      assert(send(fd, response, response_length, 0) == (ssize_t)response_length);
   }
   close(fd);
   return NULL;
}

static void start(peer_t *p)
{
   atomic_init(&p->released, 0);
   p->listener = socket(AF_INET, SOCK_STREAM, 0);
   assert(p->listener >= 0);
   struct sockaddr_in address = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
   assert(bind(p->listener, (struct sockaddr *)&address, sizeof(address)) == 0);
   assert(listen(p->listener, 1) == 0);
   socklen_t length = sizeof(address);
   assert(getsockname(p->listener, (struct sockaddr *)&address, &length) == 0);
   snprintf(p->url, sizeof(p->url), "http://127.0.0.1:%u/test", ntohs(address.sin_port));
   assert(pthread_create(&p->thread, NULL, serve, p) == 0);
}

static void finish(peer_t *p)
{
   assert(pthread_join(p->thread, NULL) == 0);
   close(p->listener);
}

static int acquire(void *opaque)
{
   peer_t *p = opaque;
   ++p->acquired;
   if (p->delay_acquire)
   {
      usleep(50000);
      return 0;
   }
   if (p->nested_url)
   {
      char *response = NULL;
      assert(agent_http_post(p->nested_url, NULL, "{}", &response, 2000, NULL) == 200);
      assert(response && strcmp(response, "{}") == 0);
      free(response);
   }
   return p->refuse ? -1 : 0;
}

static void release(void *opaque, int status)
{
   peer_t *p = opaque;
   ++p->release_count;
   p->write_status = status;
   atomic_store(&p->released, 1);
}

static int consume(const char *data, size_t size, void *opaque)
{
   (void)data;
   *(size_t *)opaque += size;
   return 0;
}

int main(void)
{
   agent_http_init();
   for (int stream = 0; stream < 2; ++stream)
      for (int scenario = 0; scenario < 3; ++scenario)
      {
         int refuse = scenario != 0;
         peer_t nested = {0};
         if (scenario != 2)
            start(&nested);
         peer_t provider = {.guarded = 1,
                            .refuse = refuse,
                            .nested_url = nested.url,
                            .delay_acquire = scenario == 2};
         start(&provider);
         agent_http_send_guard_t guard = {.context = &provider,
                                          .acquire = acquire,
                                          .release = release,
                                          .send_timeout_ms = scenario == 2 ? 10 : 2000};
         char *response = NULL;
         size_t received = 0;
         int status =
             stream ? agent_http_post_stream_guarded_bytes(provider.url, NULL, "{}", 2, consume,
                                                           &received, 3000, NULL, &guard)
                    : agent_http_post_guarded_bytes(provider.url, NULL, "{}", 2, &response, 3000,
                                                    NULL, &guard);
         assert(status == (refuse ? -2 : 200));
         assert(provider.acquired == 1 && provider.release_count == 1);
         assert(provider.write_status == (refuse ? -2 : 0));
         if (!refuse)
            assert(stream ? received == 2 : response && strcmp(response, "{}") == 0);
         free(response);
         finish(&provider);
         if (scenario != 2)
         {
            finish(&nested);
            assert(nested.received > 0);
         }
      }
   /* Buffered JSON cannot represent an embedded NUL. Exact-length streaming
    * still delivers all bytes, including binary provider event streams. */
   for (int stream = 0; stream < 2; ++stream)
      for (int chunked = 0; chunked < 2; ++chunked)
      {
         peer_t provider = {.guarded = 1, .binary_response = 1, .chunked_response = chunked};
         start(&provider);
         agent_http_send_guard_t guard = {
             .context = &provider, .acquire = acquire, .release = release};
         char *response = NULL;
         size_t received = 0;
         int status =
             stream ? agent_http_post_stream_guarded_bytes(provider.url, NULL, "{}", 2, consume,
                                                           &received, 3000, NULL, &guard)
                    : agent_http_post_guarded_bytes(provider.url, NULL, "{}", 2, &response, 3000,
                                                    NULL, &guard);
         assert(status == (stream ? 200 : -1));
         assert(stream ? received == 5 : response == NULL);
         assert(provider.acquired == 1 && provider.release_count == 1 &&
                provider.write_status == 0);
         free(response);
         finish(&provider);
      }
   /* Audio/file adapters must retain both binary boundaries. The peer checks
    * the actual multipart-like bytes and length independently of the client. */
   for (int chunked = 0; chunked < 2; ++chunked)
   {
      peer_t provider = {.binary_request = 1, .binary_response = 1, .chunked_response = chunked};
      start(&provider);
      const char bytes[] = {'A', '\0', 'B', (char)0xff};
      char *body = NULL;
      size_t length = 99;
      assert(agent_http_post_content_type_bytes(provider.url, NULL, "application/octet-stream",
                                                bytes, sizeof(bytes), &body, &length, 3000,
                                                NULL) == 200);
      assert(body && length == 5 && !memcmp(body, "{}\0{}", 5) && body[length] == '\0');
      free(body);
      finish(&provider);
   }
   /* Each header exceeded the old unaccounted 4096-byte request scratch budget. */
   char *type = malloc(10001), *auth = malloc(12001), *type_line = malloc(10019);
   assert(type && auth && type_line);
   memcpy(type, "audio/", 6);
   memset(type + 6, 'c', 9994);
   type[10000] = 0;
   memcpy(auth, "Authorization: Bearer ", 22);
   memset(auth + 22, 'k', 11978);
   auth[12000] = 0;
   snprintf(type_line, 10019, "\r\nContent-Type: %s\r\n", type);
   peer_t large_headers = {.binary_request = 1,
                           .binary_response = 1,
                           .expected_content_type = type_line,
                           .expected_auth = auth};
   start(&large_headers);
   const char upload[] = {'A', '\0', 'B', (char)0xff};
   char *audio = NULL;
   size_t audio_length = 0;
   assert(agent_http_post_content_type_bytes(large_headers.url, auth, type, upload, sizeof upload,
                                             &audio, &audio_length, 3000, NULL) == 200);
   assert(audio && audio_length == 5 && !memcmp(audio, "{}\0{}", 5));
   free(audio);
   finish(&large_headers);
   free(type_line);
   free(type);
   free(auth);
   char *invalid_body = (char *)1;
   size_t invalid_length = 99;
   assert(agent_http_post_content_type_bytes("invalid", NULL, NULL, NULL, 1, &invalid_body,
                                             &invalid_length, 3000, NULL) < 0);
   assert(!invalid_body && !invalid_length);
   /* The real socket sees exactly one original UA, and complete extra headers
    * beyond the previous 512-byte scratch-buffer limit. Ordinary calls retain
    * their default UA, including calls immediately after the native one. */
   char extra[1200];
   strcpy(extra, "User-Agent: claude-cli/2.1.227 (external, sdk-cli)\r\nx-app: cli\r\nX-Padding: ");
   memset(extra + strlen(extra), 'p', 650);
   size_t end =
       strlen("User-Agent: claude-cli/2.1.227 (external, sdk-cli)\r\nx-app: cli\r\nX-Padding: ") +
       650;
   strcpy(extra + end, "\r\nanthropic-beta: original,oauth-2025-04-20\r\n");
   for (int native = 1; native >= 0; native--)
   {
      peer_t provider = {.expected_headers = native ? extra : NULL};
      start(&provider);
      char *response = NULL;
      assert(agent_http_post(provider.url, NULL, "{}", &response, 3000, native ? extra : NULL) ==
             200);
      free(response);
      finish(&provider);
   }
   peer_t duplicate = {.refuse = 1};
   start(&duplicate);
   char *response = NULL;
   assert(agent_http_post(duplicate.url, NULL, "{}", &response, 3000,
                          "User-Agent: first\nuser-agent: second") < 0);
   assert(!response);
   finish(&duplicate);
   /* Truncated chunked or Content-Length streams must report -1, never 200. */
   for (int kind = 0; kind < 2; kind++)
   {
      peer_t cut = {.truncated_chunked = kind == 0, .truncated_fixed = kind == 1};
      start(&cut);
      size_t received = 0;
      int rc = agent_http_post_stream_bytes(cut.url, NULL, "{}", 2, consume, &received, 3000, NULL);
      assert(rc == -1);
      assert(received == 3);
      finish(&cut);
   }
   agent_http_cleanup();
   puts("http_send_guard: buffered/streaming refusal, release-before-response and nested calls "
        "pass");
   return 0;
}
