/* server.c - the server process: start-up, accept loop, one thread per
 * connection, and a clean shutdown on SIGTERM.
 *
 * Component: Operations and report
 * Owner:     Alisherov Sarvar (U2410027)
 *
 * Usage: ./server <port>
 *
 * START-UP, in this order:
 *   1. open the port (net_listen). If an old server is still shutting down,
 *      this waits for it, so two servers never use jobs.log at the same time;
 *   2. replay jobs.log and requeue RUNNING jobs (jobs_recover);
 *   3. print "server: listening on port <port>", then accept connections.
 *   Clients that connect during step 2 wait in the listen queue; nobody is
 *   served before the job table is back.
 *
 * FAIR questions this file answers:
 *   "A client connects and says nothing for ten seconds. Is anyone blocked?"
 *       -> no: every connection gets its own thread (main loop below), and
 *          only that thread waits for the silent client.
 *   "What happens on SIGTERM?" -> signal_thread().
 *   "Where do you close a finished connection?" -> connection_thread(), the
 *       one close(fd) at its end; every path goes through it.
 */
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "jobs.h"
#include "net.h"
#include "requests.h"
#include "scheduler.h"

static int listen_fd = -1;
static sigset_t stop_signals;           /* SIGTERM and SIGINT */

/* One thread per connection. The first line says who is talking:
 * "HELLO <K>" is a worker, anything else is a client request. */
static void *connection_thread(void *arg)
{
    int fd = (int)(intptr_t)arg;        /* the socket, passed by value */
    char line[MSG_MAX];

    if (net_read_line(fd, line, sizeof line) >= 0) {
        if (strncmp(line, "HELLO ", 6) == 0) {
            worker_session(fd, line);   /* returns when the worker leaves */
        } else {
            printf("server: client connected: %s\n", line);
            handle_client_request(fd, line);
        }
    }
    /* else: the client closed (or died) before sending a whole line.
     * Nothing was half done: we simply drop it. */

    close(fd);                          /* the one place a connection is closed */
    return NULL;
}

/* SIGTERM (or Ctrl-C) arrives here and only here: every thread blocks these
 * signals, and this one waits for them with sigwait(). So the server never
 * dies from SIGTERM in the middle of something; it decides how to stop. */
static void *signal_thread(void *arg)
{
    int sig;

    (void)arg;
    sigwait(&stop_signals, &sig);
    printf("server: got %s, shutting down\n", sig == SIGTERM ? "SIGTERM" : "SIGINT");

    /* Take the lock and never give it back: no thread can change a job or
     * write jobs.log any more. Every line already written is complete. */
    pthread_mutex_lock(&table_lock);
    close(listen_fd);                   /* the port is free for a new server */
    exit(0);                            /* the OS closes every other socket */
}

int main(int argc, char *argv[])
{
    pthread_t tid;
    int port, recovered, requeued;

    if (argc != 2 || (port = atoi(argv[1])) < 1 || port > 65535) {
        fprintf(stderr, "usage: %s <port>\n", argv[0]);
        return 1;
    }

    /* One line per event, even when stdout is a file or a pipe (a test
     * script's log): line buffering sends out each line at its '\n'. */
    setvbuf(stdout, NULL, _IOLBF, 0);

    /* Block SIGTERM and SIGINT here, before any thread exists: every thread
     * we create inherits the blocked set, so only signal_thread gets them. */
    sigemptyset(&stop_signals);
    sigaddset(&stop_signals, SIGTERM);
    sigaddset(&stop_signals, SIGINT);
    pthread_sigmask(SIG_BLOCK, &stop_signals, NULL);

    listen_fd = net_listen(port);
    if (listen_fd < 0) {
        perror("server: cannot listen on that port");
        return 1;
    }

    if (jobs_recover("jobs.log", &recovered, &requeued) != 0) {
        perror("server: cannot open jobs.log");
        return 1;
    }

    pthread_create(&tid, NULL, signal_thread, NULL);
    pthread_detach(tid);

    printf("server: listening on port %d\n", port);
    if (recovered > 0)
        printf("server: %d job(s) recovered from jobs.log, %d requeued\n",
               recovered, requeued);

    for (;;) {
        int fd = accept(listen_fd, NULL, NULL);
        if (fd < 0) {
            usleep(10 * 1000);          /* e.g. too many open files: breathe */
            continue;
        }
        /* The fd is passed BY VALUE (cast into the pointer itself), so the
         * next accept() cannot change it under the new thread's feet. */
        if (pthread_create(&tid, NULL, connection_thread, (void *)(intptr_t)fd) != 0) {
            close(fd);                  /* no thread, no connection: no leak */
            continue;
        }
        pthread_detach(tid);            /* nobody joins it: it cleans up itself */
    }
}
