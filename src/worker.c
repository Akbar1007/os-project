/* worker.c - runs jobs for the server: fork, exec, output capture, timeout,
 * cancel, honest exit status, no zombies.
 *
 * Component: Worker and limits
 * Owner:     Amirshoh Akhmedov (U2410044)
 *
 * Usage: ./worker <server-host> <server-port> [K]     (K = jobs at once, default 1)
 *
 * THREADS
 *   main thread    reads the server's lines: RUN starts a job (run_job),
 *                  CANCEL kills one (cancel_job).
 *   one watcher    per running job (watch_job): collects the output, enforces
 *                  the timeout, reaps the job with waitpid, sends RESULT.
 *   signal thread  waits for SIGTERM / SIGINT and shuts the worker down.
 *
 * A JOB is "/bin/sh -c <command>" in its OWN PROCESS GROUP. Its stdout and
 * stderr go into one pipe, so the output keeps the order the job wrote it.
 * Killing it = kill(-pid, SIGKILL): the minus sign kills the whole group,
 * the shell AND everything it started (sh -c "sleep 100" is two processes).
 *
 * WHY WE KILLED A JOB is remembered in its slot (slot->why), because
 * waitpid() cannot tell a timeout from a cancel from a kill by someone else.
 *
 * In watch_job(), "if (why == WHY_TIMEOUT)" is checked before WIFEXITED, so
 * a timeout kill is reported as TIMEOUT (KILLED TIMEOUT on the server), never
 * as DONE. Every child is reaped by waitpid() in its own watcher thread, so
 * no zombies are left. A cancel from the server is handled by cancel_job().
 */
#define _GNU_SOURCE                     /* for pipe2() in <unistd.h> */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "net.h"
#include "protocol.h"

/* Why we killed a job. */
#define WHY_NONE    0                   /* we did not (or: shutdown, see below) */
#define WHY_TIMEOUT 1
#define WHY_CANCEL  2

struct slot {
    int   in_use;
    char  id[ID_MAX];       /* the job's id, e.g. T14-7 */
    pid_t pid;              /* the job's shell = its process group id */
    int   why;              /* WHY_... : why we killed it */
    int   out_fd;           /* read end of the job's output pipe */
    int   timeout;          /* seconds */
};

/* Everything below is protected by `lock`. Sends to the server also happen
 * under `lock`, so two threads never mix their messages. */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct slot slots[K_MAX];
static int K = 1;
static int server_fd = -1;
static int stopping = 0;                /* 1 once we are shutting down */
static sigset_t stop_signals;           /* SIGTERM and SIGINT */

/* Milliseconds on a clock that never jumps (unlike the time of day). */
static long long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

/* lock held. Send one RESULT (header line + output bytes) to the server.
 * If that fails the server is gone: shutdown() wakes up the main thread
 * (its read returns), which then stops the worker. */
static void send_result(const char *id, const char *how, int number,
                        const char *output, int length)
{
    if (net_send_line(server_fd, "RESULT %s %s %d %d", id, how, number, length) != 0 ||
        net_send_all(server_fd, output, length) != 0)
        shutdown(server_fd, SHUT_RDWR);
}

/* lock held. Kill slot i's whole process group, remembering why.
 * Only the FIRST reason counts (a timeout that comes after a cancel does
 * not turn the cancel into a timeout). */
static void kill_job(int i, int why)
{
    if (!slots[i].in_use || slots[i].pid <= 0)
        return;                         /* never kill(-0): that is OUR group */
    if (slots[i].why == WHY_NONE)
        slots[i].why = why;
    kill(-slots[i].pid, SIGKILL);       /* minus: the whole process group */
}

/* ------------------------------------------------------------ the watcher */

/* One thread per running job: read its output, enforce its timeout, reap it,
 * report it. arg is the slot number.
 *
 * The job is OVER when both are true:
 *   - its shell has exited (and we reaped it with waitpid), and
 *   - its output pipe is closed: nothing it started still writes to it.
 * So "sleep 50 & echo hi" stays RUNNING while that background sleep runs,
 * and the timeout kills the whole group, sleep included. */
static void *watch_job(void *arg)
{
    int i = (int)(intptr_t)arg;
    char output[OUTPUT_MAX];            /* the first 64 KiB of the output */
    char chunk[4096];
    char id[ID_MAX];
    int length = 0, status = 0, why, fd, number;
    int reaped = 0;                     /* 1 once waitpid collected the shell */
    int output_closed = 0;              /* 1 once the pipe reported EOF */
    int killed = 0;                     /* 1 once we killed it: time was up */
    long long deadline;
    pid_t pid;
    const char *how;

    pthread_mutex_lock(&lock);
    pid = slots[i].pid;
    fd = slots[i].out_fd;
    snprintf(id, sizeof id, "%s", slots[i].id);
    deadline = now_ms() + 1000LL * slots[i].timeout;    /* the timer starts */
    pthread_mutex_unlock(&lock);

    for (;;) {
        long long left;
        struct pollfd p;
        ssize_t got;

        /* (a) Has the shell exited? Reap it at once: no zombie stays behind.
         *     WNOHANG: only look, never wait here. */
        if (!reaped && waitpid(pid, &status, WNOHANG) == pid)
            reaped = 1;

        /* (b) Is the job over? */
        if (reaped && output_closed)
            break;

        /* (c) Is the time up? */
        left = deadline - now_ms();
        if (left <= 0) {
            if (killed)
                break;                  /* killed 1 s ago and still not over:
                                           stop waiting for it */
            pthread_mutex_lock(&lock);
            kill_job(i, WHY_TIMEOUT);   /* the timer fired: kill + remember */
            pthread_mutex_unlock(&lock);
            killed = 1;
            deadline = now_ms() + 1000; /* the dying job gets 1 s to finish */
            continue;
        }

        /* (d) Wait for output, at most 100 ms, then look again. */
        if (output_closed) {
            usleep(10 * 1000);          /* shell still running, output closed */
            continue;
        }
        p.fd = fd;
        p.events = POLLIN;
        if (poll(&p, 1, left < 100 ? (int)left : 100) <= 0)
            continue;                   /* no output yet */
        got = read(fd, chunk, sizeof chunk);
        if (got <= 0) {
            output_closed = 1;          /* EOF: every writer closed the pipe */
            continue;
        }
        if (length < OUTPUT_MAX) {      /* keep the first 64 KiB ... */
            int keep = got;
            if (keep > OUTPUT_MAX - length)
                keep = OUTPUT_MAX - length;
            memcpy(output + length, chunk, keep);
            length += keep;
        }                               /* ... and keep reading (dropping the
                                           rest), or a big job would block on
                                           a full pipe and never finish */
    }
    close(fd);                          /* closing rule: done with the pipe */
    if (!reaped)
        waitpid(pid, &status, 0);       /* it was killed: this returns at once */

    /* Decide what really happened, free the slot, report. All under the
     *    lock: the slot is free BEFORE the server hears about it, so the
     *    server's next RUN always finds a free slot here. */
    pthread_mutex_lock(&lock);
    why = slots[i].why;
    if (why == WHY_TIMEOUT) {           /* our timeout kill -> KILLED TIMEOUT */
        how = "TIMEOUT";
        number = 0;
    } else if (why == WHY_CANCEL) {     /* our cancel kill -> CANCELLED */
        how = "CANCELLED";
        number = 0;
    } else if (WIFEXITED(status)) {     /* it called exit(): DONE <code> */
        how = "EXIT";
        number = WEXITSTATUS(status);
    } else if (WIFSIGNALED(status)) {   /* a signal we did not choose: SIGNAL n */
        how = "SIGNAL";                 /* (also our SIGKILL at shutdown: 9) */
        number = WTERMSIG(status);
    } else {
        how = "SIGNAL";
        number = 0;
    }
    slots[i].in_use = 0;
    send_result(id, how, number, output, length);
    pthread_mutex_unlock(&lock);

    printf("worker: %s ended: %s %d (%d bytes of output)\n", id, how, number, length);
    return NULL;
}

/* ------------------------------------------------- starting and cancelling */

/* The child, between fork() and exec(). The worker has threads, so only
 * simple system calls are allowed here (no printf, no malloc). */
static void start_child(int pipe_write_end, const char *command)
{
    sigset_t none;
    int devnull;

    setpgid(0, 0);                      /* my own process group */

    /* The worker blocks SIGTERM and SIGINT, and a blocked set survives exec.
     * Give the job a normal signal mask, as in a terminal. */
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, NULL);

    devnull = open("/dev/null", O_RDONLY);  /* the job reads nothing */
    if (devnull >= 0) {
        dup2(devnull, 0);
        close(devnull);
    }
    dup2(pipe_write_end, 1);            /* stdout -> pipe */
    dup2(pipe_write_end, 2);            /* stderr -> the same pipe */
    close(pipe_write_end);

    /* Always through the shell: exit 3, pipes and quotes work as in a terminal. */
    execl("/bin/sh", "sh", "-c", command, (char *)NULL);
    _exit(127);                         /* exec failed */
}

/* Start one job. The ONLY function that calls fork().
 * Every RUN must get exactly one RESULT (the server counts slots that way),
 * so if the job cannot start we still send a RESULT. */
static void run_job(const char *id, int timeout, const char *command)
{
    static const char no_start[] = "worker: could not start the job\n";
    int i, p[2];
    pid_t pid;
    pthread_t tid;

    pthread_mutex_lock(&lock);
    if (stopping) {                     /* leaving: the server requeues it */
        pthread_mutex_unlock(&lock);
        return;
    }
    for (i = 0; i < K && slots[i].in_use; i++)
        ;                               /* find a free slot */

    /* O_CLOEXEC: this pipe is closed in every OTHER job we exec later, so no
     * job can keep another job's pipe open (that would hide its EOF). */
    if (i == K || pipe2(p, O_CLOEXEC) < 0) {
        send_result(id, "EXIT", 127, no_start, sizeof no_start - 1);
        pthread_mutex_unlock(&lock);
        return;
    }

    pid = fork();
    if (pid < 0) {
        close(p[0]);
        close(p[1]);
        send_result(id, "EXIT", 127, no_start, sizeof no_start - 1);
        pthread_mutex_unlock(&lock);
        return;
    }
    if (pid == 0)
        start_child(p[1], command);     /* the child: never returns */

    /* The parent. */
    setpgid(pid, pid);  /* also here: no matter who runs first, the group
                           exists before anyone may kill(-pid) */
    close(p[1]);        /* closing rule: only the child writes. Otherwise
                           the pipe never reports EOF to us. */
    slots[i].in_use = 1;
    snprintf(slots[i].id, sizeof slots[i].id, "%s", id);
    slots[i].pid = pid;
    slots[i].why = WHY_NONE;
    slots[i].out_fd = p[0];
    slots[i].timeout = timeout;

    if (pthread_create(&tid, NULL, watch_job, (void *)(intptr_t)i) != 0) {
        /* No watcher: kill and reap it ourselves, and still report. */
        kill(-pid, SIGKILL);
        waitpid(pid, NULL, 0);
        close(p[0]);
        slots[i].in_use = 0;
        send_result(id, "EXIT", 127, no_start, sizeof no_start - 1);
    } else {
        pthread_detach(tid);
        printf("worker: %s started (pid %d, timeout %d s): %s\n", id, (int)pid, timeout, command);
    }
    pthread_mutex_unlock(&lock);
}

/* CANCEL <id>: kill that job and remember it was a cancel. Its watcher then
 * sees the pipe close, reaps it and reports CANCELLED. */
static void cancel_job(const char *id)
{
    int i;

    pthread_mutex_lock(&lock);
    for (i = 0; i < K; i++) {
        if (slots[i].in_use && strcmp(slots[i].id, id) == 0) {
            kill_job(i, WHY_CANCEL);
            printf("worker: %s cancelled\n", id);
        }
    }
    pthread_mutex_unlock(&lock);
}

/* --------------------------------------------------------------- shutdown */

/* The one way out. SIGTERM (or SIGINT) lands here and only here, because all
 * threads block those signals and this thread waits for them with sigwait().
 * Losing the server ends up here too (the main thread sends us SIGTERM). */
static void *signal_thread(void *arg)
{
    int sig, i, busy, waited;

    (void)arg;
    sigwait(&stop_signals, &sig);
    printf("worker: stopping, killing my jobs\n");

    /* Kill every running job. The reason stays WHY_NONE: it was neither a
     * timeout nor a cancel, so the watchers report what waitpid says:
     * killed by signal 9 -> RESULT SIGNAL 9 -> the server shows KILLED SIGNAL 9. */
    pthread_mutex_lock(&lock);
    stopping = 1;                       /* run_job starts nothing new */
    for (i = 0; i < K; i++)
        kill_job(i, WHY_NONE);
    pthread_mutex_unlock(&lock);

    /* Wait (at most 1 s) until every watcher has reaped and reported its job. */
    for (waited = 0; waited < 100; waited++) {
        pthread_mutex_lock(&lock);
        for (busy = 0, i = 0; i < K; i++)
            busy += slots[i].in_use;
        pthread_mutex_unlock(&lock);
        if (busy == 0)
            break;
        usleep(10 * 1000);
    }

    pthread_mutex_lock(&lock);
    net_send_line(server_fd, "BYE");    /* best effort: the server may be gone */
    pthread_mutex_unlock(&lock);
    printf("worker: bye\n");
    exit(0);
}

/* ------------------------------------------------------------------- main */

int main(int argc, char *argv[])
{
    char line[MSG_MAX], id[ID_MAX];
    int port, timeout, pos, tries, fd;
    struct timeval send_limit = { 1, 0 };   /* 1 second */
    pthread_t tid;

    setvbuf(stdout, NULL, _IOLBF, 0);   /* one log line at a time, even into a file */

    if (argc < 3 || argc > 4 || (port = atoi(argv[2])) < 1 || port > 65535) {
        fprintf(stderr, "usage: %s <server-host> <server-port> [K]\n", argv[0]);
        return 1;
    }
    if (argc == 4) {
        char *end;
        K = (int)strtol(argv[3], &end, 10);
        if (*argv[3] == '\0' || *end != '\0')
            K = 0;                      /* not a whole number: rejected below */
    }
    if (K < 1 || K > K_MAX) {
        fprintf(stderr, "worker: K must be 1..%d\n", K_MAX);
        return 1;
    }

    /* Block SIGTERM and SIGINT before any thread exists: all threads inherit
     * this, so only signal_thread (sigwait) ever receives them. */
    sigemptyset(&stop_signals);
    sigaddset(&stop_signals, SIGTERM);
    sigaddset(&stop_signals, SIGINT);
    pthread_sigmask(SIG_BLOCK, &stop_signals, NULL);
    pthread_create(&tid, NULL, signal_thread, NULL);
    pthread_detach(tid);

    /* The server may have been started a moment ago and still be reading its
     * journal: try for up to 5 seconds before giving up. */
    for (tries = 0; (fd = net_connect(argv[1], port)) < 0; tries++) {
        if (tries == 50) {
            fprintf(stderr, "worker: cannot connect to %s:%d\n", argv[1], port);
            return 1;
        }
        usleep(100 * 1000);
    }

    /* A send never waits more than 1 s: reporting is best effort and must
     * never make the worker hang (for example while shutting down). */
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &send_limit, sizeof send_limit);

    pthread_mutex_lock(&lock);
    server_fd = fd;                     /* other threads read it under the lock */
    pthread_mutex_unlock(&lock);

    if (net_send_line(fd, "HELLO %d", K) != 0) {
        fprintf(stderr, "worker: cannot talk to %s:%d\n", argv[1], port);
        return 1;
    }
    printf("worker: connected to %s:%d, K=%d\n", argv[1], port, K);

    /* The main loop: one line from the server at a time. */
    while (net_read_line(fd, line, sizeof line) >= 0) {
        /* RUN <id> <timeout> <command>: %n tells where the command starts */
        if (sscanf(line, "RUN %31s %d%n", id, &timeout, &pos) == 2 && line[pos] == ' ')
            run_job(id, timeout, line + pos + 1);
        else if (sscanf(line, "CANCEL %31s", id) == 1)
            cancel_job(id);
        else if (strncmp(line, "ERR ", 4) == 0)
            fprintf(stderr, "worker: server says: %s\n", line + 4);
    }

    /* The connection is gone. If we are not stopping already (after a BYE
     * the server closes it, that is normal), the server died: stop the same
     * way as on SIGTERM - kill, reap, (try to) report, exit.
     * The main thread must not return from main(): that would exit at once,
     * before the jobs are killed. So it waits here until signal_thread calls
     * exit(). */
    pthread_mutex_lock(&lock);
    if (!stopping) {
        printf("worker: lost the connection to the server\n");
        kill(getpid(), SIGTERM);        /* -> signal_thread */
    }
    pthread_mutex_unlock(&lock);
    for (;;)
        pause();
}
