/* scheduler.c - the workers, their free slots, the policy and the dispatch.
 *
 * Component: Scheduler and policy
 * Owner:     Anvarov Abdulmajid (U2410033)
 *
 * A worker connects, says "HELLO <K>", and the server remembers it with K
 * free slots (the "limit" pattern: K jobs at most on that worker at once).
 * Whenever a worker has a free slot and a job is QUEUED, dispatch() asks the
 * policy which job goes next and sends it: "RUN <id> <timeout> <command>".
 * Every RUN comes back as exactly one RESULT, which frees the slot again.
 *
 * POLICY: priority with aging (see effective_priority and pick_next_job).
 *
 * FAIR questions this file answers:
 *   "Switch to priority now. What starves, and what stops it?"
 *       -> low priority jobs starve while higher ones keep arriving; aging
 *          (effective_priority) stops it. Set AGING_STEP_SEC (scheduler.h)
 *          to 1000000 to switch aging off and watch a priority-0 job starve.
 *   "Where is the dispatch decision?" -> dispatch() and pick_next_job().
 *   "Where is the trace for the report?" -> the "sent to worker" line that
 *       dispatch() prints for every decision (tests/policy_trace.sh).
 */
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <stdlib.h>

#include "scheduler.h"
#include "net.h"

struct worker {
    int in_use;         /* this entry of the table describes a connected worker */
    int alive;          /* 0 once sending to it failed: give it no more jobs */
    int number;         /* 1, 2, 3 ... for the log lines */
    int fd;             /* its TCP connection */
    int slots;          /* K: how many jobs it runs at once */
    int free_slots;     /* K minus the jobs it is running now */
};

/* Protected by table_lock, like the job table. */
static struct worker workers[MAX_WORKERS];
static int next_worker_number = 1;

/* ----------------------------------------------------------------- policy */

/* Priority with aging: +1 for every AGING_STEP_SEC seconds of waiting,
 * never above PRIORITY_MAX. */
static int effective_priority(const struct job *j, long now)
{
    long waited = now - j->submitted;
    long p;

    if (waited < 0)
        waited = 0;                     /* the clock was set back */
    p = j->priority + waited / AGING_STEP_SEC;
    return p > PRIORITY_MAX ? PRIORITY_MAX : (int)p;
}

/* lock held. The QUEUED job that should run next, or NULL if none waits.
 * We look at the jobs in id order (oldest first) and keep the first one with
 * the highest effective priority: with '>' (not '>='), a later job with the
 * SAME effective priority never replaces an older one, so ties go to the
 * oldest. A simple scan: fast enough for thousands of jobs. */
static struct job *pick_next_job(long now)
{
    struct job *best = NULL;
    int best_priority = -1;
    int n;

    for (n = 1; n <= jobs_count(); n++) {
        struct job *j = jobs_get(n);
        if (j == NULL || j->state != ST_QUEUED)
            continue;
        if (effective_priority(j, now) > best_priority) {
            best = j;
            best_priority = effective_priority(j, now);
        }
    }
    return best;
}

/* lock held. The connected worker with the most free slots (spreads the jobs
 * over the workers), or -1 if every slot everywhere is busy. */
static int pick_worker(void)
{
    int w, best = -1;

    for (w = 0; w < MAX_WORKERS; w++) {
        if (!workers[w].in_use || !workers[w].alive || workers[w].free_slots == 0)
            continue;
        if (best == -1 || workers[w].free_slots > workers[best].free_slots)
            best = w;
    }
    return best;
}

/* lock held. Sending failed: the worker is gone or broken. Give it no more
 * jobs and wake up its session thread (its read fails now), which then puts
 * its jobs back in the queue. */
static void worker_failed(int w)
{
    workers[w].alive = 0;
    shutdown(workers[w].fd, SHUT_RDWR);
}

/* --------------------------------------------------------------- dispatch */

void dispatch(void)
{
    for (;;) {
        long now = time(NULL);
        int w = pick_worker();
        struct job *j;

        if (w < 0)
            return;                     /* no free slot anywhere */
        j = pick_next_job(now);
        if (j == NULL)
            return;                     /* nothing is waiting */

        if (set_state(j, ST_RUNNING, 0) != 0)
            return;                     /* journal failed: try at the next event */
        j->worker = w;
        workers[w].free_slots--;

        /* FAIR: the trace line - which job, to whom, and why it won. */
        printf("server: job %s sent to worker %d (priority %d, waited %ld s, effective %d)\n",
               j->id, workers[w].number, j->priority, now - j->submitted,
               effective_priority(j, now));

        /* Sends to workers only happen while table_lock is held, so two
         * threads never mix their lines on one worker connection. */
        if (net_send_line(workers[w].fd, "RUN %s %d %s",
                          j->id, j->timeout, j->command) != 0)
            worker_failed(w);           /* the job is requeued when it leaves */
    }
}

void scheduler_send_cancel(int w, const char *id)
{
    if (w < 0 || w >= MAX_WORKERS || !workers[w].in_use || !workers[w].alive)
        return;
    if (net_send_line(workers[w].fd, "CANCEL %s", id) != 0)
        worker_failed(w);
}

/* ------------------------------------------------- one worker's connection */

/* lock held. A table entry for a new worker, or -1 if the table is full. */
static int add_worker(int fd, int k)
{
    int w;

    for (w = 0; w < MAX_WORKERS; w++) {
        if (!workers[w].in_use) {
            workers[w].in_use = 1;
            workers[w].alive = 1;
            workers[w].number = next_worker_number++;
            workers[w].fd = fd;
            workers[w].slots = k;
            workers[w].free_slots = k;
            return w;
        }
    }
    return -1;
}

/* "RESULT <id> <how> <number> <length>" followed by <length> bytes of output.
 * Returns 0, or -1 if the worker broke the protocol or vanished mid-message. */
static int handle_result(int w, int fd, const char *line)
{
    char id[ID_MAX], how[16], text[64];
    int number, length;
    enum job_state state;
    char *output;
    struct job *j;

    if (sscanf(line, "RESULT %31s %15s %d %d", id, how, &number, &length) != 4 ||
        length < 0 || length > OUTPUT_MAX)
        return -1;

    /* Read the output BEFORE taking the lock: reading from the network may
     * be slow, and nobody else should wait for it. */
    output = malloc(length + 1);
    if (output == NULL)
        return -1;
    if (net_read_exact(fd, output, length) != 0) {
        free(output);                   /* worker died mid-message: keep nothing */
        return -1;
    }

    /* What the worker saw -> the job's final state. */
    if (strcmp(how, "EXIT") == 0)
        state = ST_DONE;
    else if (strcmp(how, "TIMEOUT") == 0)
        state = ST_KILLED_TIMEOUT;
    else if (strcmp(how, "SIGNAL") == 0)
        state = ST_KILLED_SIGNAL;
    else if (strcmp(how, "CANCELLED") == 0)
        state = ST_CANCELLED;
    else {
        free(output);
        return -1;                      /* not our protocol: drop this worker */
    }

    pthread_mutex_lock(&table_lock);
    if (workers[w].free_slots < workers[w].slots)
        workers[w].free_slots++;        /* one RESULT per RUN: a slot is free */

    j = jobs_find(id);
    if (j != NULL && j->state == ST_RUNNING && j->worker == w) {
        if (jobs_finish(j, state, number, output, length) == 0) {
            state_text(state, number, text, sizeof text);
            printf("server: job %s finished: %s (%d bytes of output)\n", id, text, length);
        }
    } else {
        /* e.g. the job was cancelled while running: the server already
         * answered CANCELLED, this late result changes nothing. */
        printf("server: result for %s ignored (it is no longer running there)\n", id);
    }
    dispatch();                         /* that slot can take the next job */
    pthread_mutex_unlock(&table_lock);

    free(output);
    return 0;
}

void worker_session(int fd, const char *hello)
{
    char line[MSG_MAX];
    int k, w, requeued, number = 0;

    if (sscanf(hello, "HELLO %d", &k) != 1 || k < 1 || k > K_MAX) {
        net_send_line(fd, "ERR bad HELLO");
        return;
    }

    pthread_mutex_lock(&table_lock);
    w = add_worker(fd, k);
    if (w >= 0) {
        number = workers[w].number;
        printf("server: worker %d connected, K=%d\n", number, k);
        dispatch();                     /* waiting jobs can start now */
    }
    pthread_mutex_unlock(&table_lock);
    if (w < 0) {
        net_send_line(fd, "ERR too many workers");
        return;
    }

    /* Listen to this worker until it says BYE or its connection ends. */
    while (net_read_line(fd, line, sizeof line) >= 0) {
        if (strcmp(line, "BYE") == 0)
            break;                      /* goodbye: it reported its jobs first */
        if (strncmp(line, "RESULT ", 7) == 0 && handle_result(w, fd, line) != 0)
            break;                      /* broken message: drop this worker */
    }

    /* The worker is gone (BYE, crash, or network). Whatever it was still
     * running goes back to the queue - see jobs_requeue_worker(). */
    pthread_mutex_lock(&table_lock);
    workers[w].in_use = 0;
    requeued = jobs_requeue_worker(w);
    printf("server: worker %d left, %d job(s) back in the queue\n", number, requeued);
    dispatch();                         /* maybe another worker can take them */
    pthread_mutex_unlock(&table_lock);
}
