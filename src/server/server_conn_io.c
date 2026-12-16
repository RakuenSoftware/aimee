/* Thin compatibility adapter forwarding server_conn_io.h to ouroboros-connection. */
#include "server_conn_io.h"

#include <ouroboros/connection/conn_io.h>

void server_conn_io_set_ssl(int fd, SSL *ssl)
{
   ouro_conn_io_set_ssl(fd, ssl);
}

void server_conn_io_clear(int fd)
{
   ouro_conn_io_clear(fd);
}

int server_conn_io_has_ssl(int fd)
{
   return ouro_conn_io_has_ssl(fd);
}

SSL *server_conn_io_get_ssl(int fd)
{
   return ouro_conn_io_get_ssl(fd);
}

int server_conn_io_read(int fd, void *buf, int n)
{
   return ouro_conn_io_read(fd, buf, n);
}

int server_conn_io_write_all(int fd, const void *buf, int n)
{
   return ouro_conn_io_write_all(fd, buf, n);
}

int server_conn_accept(int listen_fd)
{
   return ouro_conn_accept(listen_fd);
}
