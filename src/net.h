/* net.h - small TCP helpers used by the client, the server and the worker.
 *
 * Component: Protocol and client
 * Owner:     Axmatov Izzatillo (U2410040)
 *
 * There is no net.h from the instructor for this project, so this is ours.
 * Every function returns -1 on failure, so the callers can stay short.
 */
#ifndef NET_H
#define NET_H

#include <stddef.h>

/* Server side: open TCP <port> on all interfaces and start listening.
 * If another server still holds the port (it may be shutting down), keep
 * trying for up to 3 seconds. Returns the listening socket, or -1. */
int net_listen(int port);

/* Client side: connect to <host>:<port> (a name or an address like 127.0.0.1).
 * One attempt. Returns the connected socket, or -1. */
int net_connect(const char *host, int port);

/* Send all n bytes, even if the kernel takes them in pieces. 0 or -1. */
int net_send_all(int fd, const void *buf, size_t n);

/* Send one protocol line: works like printf, and adds the '\n' for you.
 * Example: net_send_line(fd, "OK %s", id);   Returns 0 or -1. */
int net_send_line(int fd, const char *format, ...);

/* Read one line (up to '\n') into buf, without the '\n'.
 * Returns its length (0 or more), or -1 when the connection closed or failed
 * before a whole line arrived, or when the line does not fit in buf. */
int net_read_line(int fd, char *buf, int size);

/* Read exactly n bytes. Returns 0, or -1 if the connection ended first. */
int net_read_exact(int fd, void *buf, size_t n);

#endif
