/* server_conn_io.h: HTTP connection I/O shim forwarded to ouroboros-connection. */
#ifndef DEC_SERVER_CONN_IO_H
#define DEC_SERVER_CONN_IO_H 1

#include <openssl/ssl.h>
#include <ouroboros/connection/conn_io.h>

#ifdef __cplusplus
extern "C"
{
#endif

   static inline void server_conn_io_set_ssl(int fd, SSL *ssl)
   {
      ouro_conn_io_set_ssl(fd, ssl);
   }

   static inline void server_conn_io_clear(int fd)
   {
      ouro_conn_io_clear(fd);
   }

   static inline int server_conn_io_read(int fd, void *buf, int n)
   {
      return ouro_conn_io_read(fd, buf, n);
   }

   static inline int server_conn_io_write_all(int fd, const void *buf, int n)
   {
      return ouro_conn_io_write_all(fd, buf, n);
   }

   static inline int server_conn_io_has_ssl(int fd)
   {
      return ouro_conn_io_has_ssl(fd);
   }

   static inline SSL *server_conn_io_get_ssl(int fd)
   {
      return ouro_conn_io_get_ssl(fd);
   }

   static inline int server_conn_accept(int listen_fd)
   {
      return ouro_conn_accept(listen_fd);
   }

#ifdef __cplusplus
}
#endif

#endif /* DEC_SERVER_CONN_IO_H */
