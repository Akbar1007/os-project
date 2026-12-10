/* jobs.c - the job table, the job states and the journal (jobs.log).
 *
 * Component: Durability and recovery
 * Owner:     Akbar Axmedov (U2410041)
 *
 * THE IDEA (Details 2): the server keeps a diary, jobs.log. Every time it
 * changes a job, it FIRST writes one line describing the change into the
 * file (journal_append also calls fsync), and only THEN changes the table
 * and answers. When the server starts again, it reads the file from the top,
 * repeats every line (apply_line) and the table is back.
 *
 * Two kinds of line:
 *   SUBMIT T14-7 10 0 1765000000 sort big.txt   (id timeout priority time command)
 *   STATE T14-7 DONE 0                          (id and the new state)
 *
 * FAIR questions this file answers:
 *   "Show the line that is written before the answer."
 *       -> jobs_submit() and set_state(): journal_append() comes first;
 *          the caller answers the client only after these return.
 *   "Why does apply_line never write to the journal?"
 *       -> at start we replay the journal with apply_line alone; if it wrote,
 *          every line would be written a second time.
 *   "kill -9 vs a power cut?"  -> kill -9 ends the server, not the OS: bytes
 *       already given to the OS with write() still reach the disk. A power cut
 *       ends the OS too: only fsync (inside journal_append) protects us there.
 *   "I cancel a running job. Which processes notice, and how?" -> jobs_cancel().
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "jobs.h"
#include "journal.h"
#include "scheduler.h"

#define MAX_JOBS 100000
#define OUT_DIR  "out"

pthread_mutex_t table_lock = PTHREAD_MUTEX_INITIALIZER;

static struct job *jobs[MAX_JOBS + 1];  /* jobs[n] is job T14-n (jobs[0] unused) */
static int highest = 0;                 /* the highest job number used so far */
static int journal_fd = -1;             /* jobs.log, open for appending */

/* ---------------------------------------------------------------- helpers */

/* "T14-7" -> 7. Returns 0 if id is not exactly an id we could have issued
 * (wrong team, "T14-007", "T14-7x", ...). */
static int number_of(const char *id)
{
    char again[ID_MAX];
    int n;

    if (sscanf(id, TEAM_PREFIX "%d", &n) != 1 || n < 1 || n > MAX_JOBS)
        return 0;
    snprintf(again, sizeof again, TEAM_PREFIX "%d", n);
    if (strcmp(again, id) != 0)         /* write it back: must be the same text */
        return 0;
    return n;
}

/* out/T14-7.out : where the output of job T14-7 is kept. */
static void output_path(const char *id, char *path, int size)
{
    snprintf(path, size, OUT_DIR "/%s.out", id);
}

void state_text(enum job_state state, int value, char *buf, int size)
{
    switch (state) {
    case ST_QUEUED:         snprintf(buf, size, "QUEUED"); break;
    case ST_RUNNING:        snprintf(buf, size, "RUNNING"); break;
    case ST_DONE:           snprintf(buf, size, "DONE %d", value); break;
    case ST_KILLED_TIMEOUT: snprintf(buf, size, "KILLED TIMEOUT"); break;
    case ST_KILLED_SIGNAL:  snprintf(buf, size, "KILLED SIGNAL %d", value); break;
    case ST_CANCELLED:      snprintf(buf, size, "CANCELLED"); break;
    }
}

/* The opposite of state_text: "DONE 3" -> ST_DONE, 3. Returns 0 or -1. */
static int parse_state(const char *text, enum job_state *state, int *value)
{
    *value = 0;
    if (strcmp(text, "QUEUED") == 0)
        *state = ST_QUEUED;
    else if (strcmp(text, "RUNNING") == 0)
        *state = ST_RUNNING;
    else if (sscanf(text, "DONE %d", value) == 1)
        *state = ST_DONE;
    else if (strcmp(text, "KILLED TIMEOUT") == 0)
        *state = ST_KILLED_TIMEOUT;
    else if (sscanf(text, "KILLED SIGNAL %d", value) == 1)
        *state = ST_KILLED_SIGNAL;
    else if (strcmp(text, "CANCELLED") == 0)
        *state = ST_CANCELLED;
    else
        return -1;
    return 0;
}

int job_is_finished(const struct job *j)
{
    return j->state != ST_QUEUED && j->state != ST_RUNNING;
}

/* ------------------------------------------------------------- apply_line */

/* Change the TABLE according to one journal line. Never writes the journal.
 * Used in two places: replaying jobs.log at start, and right after
 * journal_append() in jobs_submit() / set_state(). A line it does not
 * understand is skipped. */
static void apply_line(const char *line)
{
    char id[ID_MAX];
    int n, timeout, priority, pos = 0, value;
    long submitted;
    enum job_state state;
    struct job *j;

    /* SUBMIT <id> <timeout> <priority> <time> <command> */
    if (sscanf(line, "SUBMIT %31s %d %d %ld%n", id, &timeout, &priority,
               &submitted, &pos) == 4 && line[pos] == ' ') {
        n = number_of(id);
        if (n == 0 || jobs[n] != NULL)
            return;                     /* bad or repeated id: skip the line */
        j = calloc(1, sizeof *j);
        if (j == NULL)
            return;
        j->command = strdup(line + pos + 1);   /* the rest of the line */
        if (j->command == NULL) {
            free(j);
            return;
        }
        j->number = n;
        snprintf(j->id, sizeof j->id, "%s", id);
        j->timeout = timeout;
        j->priority = priority;
        j->submitted = submitted;
        j->state = ST_QUEUED;
        j->value = 0;
        j->worker = -1;
        jobs[n] = j;
        if (n > highest)
            highest = n;                /* new ids continue after this one */
        return;
    }

    /* STATE <id> <state words> */
    if (sscanf(line, "STATE %31s %n", id, &pos) == 1 && pos > 0) {
        n = number_of(id);
        if (n == 0 || jobs[n] == NULL)
            return;                     /* a job we do not know: skip */
        if (parse_state(line + pos, &state, &value) != 0)
            return;                     /* a state we do not know: skip */
        jobs[n]->state = state;         /* the ONLY place a state is assigned */
        jobs[n]->value = value;
        return;
    }
    /* anything else: skipped */
}

/* --------------------------------------------------------------- recovery */

int jobs_recover(const char *journal_path, int *recovered, int *requeued)
{
    char line[JOURNAL_LINE];
    int r, n;

    mkdir(OUT_DIR, 0755);               /* fails harmlessly if it exists */

    /* 1. Read the journal from the top and repeat every line. */
    r = journal_read_open(journal_path);    /* -1 if no journal: first start */
    while (journal_next(r, line, sizeof line) == 1)
        apply_line(line);
    journal_read_close(r);

    /* 2. Open it for appending (a torn last line is cut off here). */
    journal_fd = journal_open(journal_path);
    if (journal_fd < 0)
        return -1;

    /* 3. Nothing can be running yet: no worker is connected. A job that was
     *    RUNNING when the old server died goes back to QUEUED and will run
     *    again from the start (journaled, like every other change). */
    *recovered = 0;
    *requeued = 0;
    for (n = 1; n <= highest; n++) {
        if (jobs[n] == NULL)
            continue;
        (*recovered)++;
        if (jobs[n]->state == ST_RUNNING && set_state(jobs[n], ST_QUEUED, 0) == 0)
            (*requeued)++;
    }
    return 0;
}

/* ------------------------------------------------------- changing the table */

struct job *jobs_submit(const char *command, int timeout, int priority)
{
    char line[JOURNAL_LINE], id[ID_MAX], path[64];
    int n;

    if (highest >= MAX_JOBS)
        return NULL;                    /* table full */
    n = highest + 1;
    snprintf(id, sizeof id, TEAM_PREFIX "%d", n);
    snprintf(line, sizeof line, "SUBMIT %s %d %d %ld %s",
             id, timeout, priority, (long)time(NULL), command);

    /* An out/ file with this name can only be left over from an older
     * jobs.log (deleted since): it is not this job's output. */
    output_path(id, path, sizeof path);
    unlink(path);

    /* FAIR: write first ... */
    if (journal_append(journal_fd, line) != 0) {
        highest = n;    /* this id is used up anyway: the line may still have
                           reached the file, and an id is never issued twice */
        return NULL;
    }
    apply_line(line);                   /* ... then change the table */
    return jobs[n];                     /* ... and the caller answers last */
}

/* FAIR: THE one function that changes a job's state. */
int set_state(struct job *j, enum job_state state, int value)
{
    char line[JOURNAL_LINE], text[64];

    state_text(state, value, text, sizeof text);
    snprintf(line, sizeof line, "STATE %s %s", j->id, text);

    if (journal_append(journal_fd, line) != 0)  /* 1. on the disk first */
        return -1;                              /*    (no change at all) */
    apply_line(line);                           /* 2. then the table */
    return 0;
}

int jobs_finish(struct job *j, enum job_state state, int value,
                const char *output, int length)
{
    char path[64];
    int fd, done = 0;

    /* The output file is written (and fsync'ed) BEFORE the final state is
     * journaled: a job that the journal calls finished always has its output. */
    output_path(j->id, path, sizeof path);
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) {
        while (done < length) {
            ssize_t w = write(fd, output + done, length - done);
            if (w <= 0)
                break;
            done += w;
        }
        fsync(fd);
        close(fd);
    } else {
        fprintf(stderr, "server: cannot write %s\n", path);
    }
    return set_state(j, state, value);
}

/* FAIR: "I cancel a running job. Which processes notice, and how?"
 *   1. this server thread journals CANCELLED (set_state) and the client is
 *      answered right after;
 *   2. the server sends "CANCEL <id>" to the worker running it
 *      (scheduler_send_cancel);
 *   3. the worker's main thread reads it, remembers "cancel" as the reason and
 *      kills the job's whole process group with kill(-pid, SIGKILL);
 *   4. the job's shell and its children die; the worker's watcher thread sees
 *      the pipe close, reaps the shell with waitpid and sends RESULT CANCELLED;
 *   5. the server frees that worker slot and dispatches the next job. */
int jobs_cancel(struct job *j)
{
    char path[64];
    int was_running = (j->state == ST_RUNNING);
    int worker = j->worker;

    if (job_is_finished(j))
        return CANCEL_TOO_LATE;         /* a finished job cannot be cancelled */
    if (set_state(j, ST_CANCELLED, 0) != 0)
        return CANCEL_FAILED;

    output_path(j->id, path, sizeof path);
    unlink(path);                       /* a cancelled job has no output */

    if (was_running)
        scheduler_send_cancel(worker, j->id);
    return CANCEL_OK;
}

/* "What happens when a worker says goodbye (or just disappears)?"
 * The jobs it was running go back to the queue and run again elsewhere.
 * (Jobs it reported before leaving are already finished: not touched.) */
int jobs_requeue_worker(int worker)
{
    int n, count = 0;

    for (n = 1; n <= highest; n++) {
        struct job *j = jobs[n];
        if (j != NULL && j->state == ST_RUNNING && j->worker == worker &&
            set_state(j, ST_QUEUED, 0) == 0) {
            j->worker = -1;
            count++;
        }
    }
    return count;
}

/* ---------------------------------------------------------------- lookups */

struct job *jobs_find(const char *id)
{
    int n = number_of(id);
    return n == 0 ? NULL : jobs[n];
}

struct job *jobs_get(int n)
{
    return (n < 1 || n > MAX_JOBS) ? NULL : jobs[n];
}

int jobs_count(void)
{
    return highest;
}

int jobs_read_output(const char *id, char *buf, int size)
{
    char path[64];
    int fd, total = 0;

    output_path(id, path, sizeof path);
    fd = open(path, O_RDONLY);
    if (fd < 0)
        return 0;                       /* no file: no output */
    while (total < size) {
        ssize_t got = read(fd, buf + total, size - total);
        if (got <= 0)
            break;
        total += got;
    }
    close(fd);
    return total;
}
