/* net.c - small TCP helpers used by the client, the server and the worker.
 *
 * Component: Protocol and client
 * Owner:     Axmatov Izzatillo (U2410040)
 *
 * FAIR questions this file answers:
 *   "One write is not one read. Where do you handle that?"
 *       -> net_read_line() and net_read_exact() loop until they have it all;
 *          net_send_all() loops until the kernel took every byte.
 *   "A client dies half way through a submit. Where does your read loop
 *    handle that?"  -> net_read_line(): read() returns 0 before the '\n',
 *          so it returns -1 and the server drops the half request.
 */
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "net.h"
#include "protocol.h"

int net_listen(int port)
{
    struct sockaddr_in addr;
    int fd, yes = 1, tries;

    /* SOCK_CLOEXEC: programs started with exec() do not inherit this socket. */
    fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -1;

    /* SO_REUSEADDR: a new server may use the port at once, even while old
     * connections of the previous server are still in TIME_WAIT. */
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);

    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);      /* all interfaces */
    addr.sin_port = htons(port);

    /* If an old server is still shutting down, it still owns the port:
     * try again every 100 ms, for at most 3 seconds. */
    for (tries = 0; bind(fd, (struct sockaddr *)&addr, sizeof addr) < 0; tries++) {
        if (errno != EADDRINUSE || tries >= 30) {
            close(fd);
            return -1;
        }
        usleep(100 * 1000);
    }

    if (listen(fd, 64) < 0) {          /* up to 64 clients may wait in line */
        close(fd);
        return -1;
    }
    return fd;
}

int net_connect(const char *host, int port)
{
    struct addrinfo hints, *list, *a;
    char port_text[16];
    int fd = -1;

    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;          /* IPv4, like the server */
    hints.ai_socktype = SOCK_STREAM;    /* TCP */
    snprintf(port_text, sizeof port_text, "%d", port);

    /* getaddrinfo turns "127.0.0.1" or a host name into addresses. */
    if (getaddrinfo(host, port_text, &hints, &list) != 0)
        return -1;

    for (a = list; a != NULL; a = a->ai_next) {
        fd = socket(a->ai_family, a->ai_socktype | SOCK_CLOEXEC, a->ai_protocol);
        if (fd < 0)
            continue;
        if (connect(fd, a->ai_addr, a->ai_addrlen) == 0)
            break;                      /* connected */
        close(fd);                      /* this address failed: no leak */
        fd = -1;
    }
    freeaddrinfo(list);
    return fd;
}

int net_send_all(int fd, const void *buf, size_t n)
{
    const char *p = buf;

    while (n > 0) {
        /* MSG_NOSIGNAL: if the other side is gone we get -1 (EPIPE) here,
         * instead of a SIGPIPE signal that would kill our whole process. */
        ssize_t sent = send(fd, p, n, MSG_NOSIGNAL);
        if (sent < 0) {
            if (errno == EINTR)
                continue;               /* interrupted by a signal: try again */
            return -1;
        }
        p += sent;                      /* the kernel may take only a part */
        n -= sent;
    }
    return 0;
}

int net_send_line(int fd, const char *format, ...)
{
    char line[MSG_MAX];
    va_list args;
    int n;

    va_start(args, format);
    n = vsnprintf(line, sizeof line - 1, format, args);   /* leave room for '\n' */
    va_end(args);
    if (n < 0 || n >= (int)sizeof line - 1)
        return -1;                      /* too long for one protocol line */

    line[n] = '\n';
    return net_send_all(fd, line, n + 1);   /* the whole line in one send */
}

int net_read_line(int fd, char *buf, int size)
{
    int n = 0;
    char c;

    /* One byte at a time: simple, and we never read past the '\n'.
     * (After a RESULT or DATA line come raw bytes that are not ours to take.) */
    for (;;) {
        ssize_t got = read(fd, &c, 1);
        if (got == 0)
            return -1;                  /* FAIR: the other side closed before '\n' */
        if (got < 0) {
            if (errno == EINTR)
                continue;
            return -1;                  /* error, e.g. connection reset */
        }
        if (c == '\n')
            break;                      /* a whole line */
        if (n >= size - 1)
            return -1;                  /* longer than any valid message */
        buf[n++] = c;
    }
    if (n > 0 && buf[n - 1] == '\r')    /* accept "\r\n" too (telnet, some nc) */
        n--;
    buf[n] = '\0';
    return n;
}

int net_read_exact(int fd, void *buf, size_t n)
{
    char *p = buf;

    while (n > 0) {
        ssize_t got = read(fd, p, n);
        if (got == 0)
            return -1;                  /* closed before all bytes arrived */
        if (got < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        p += got;
        n -= got;
    }
    return 0;
}
