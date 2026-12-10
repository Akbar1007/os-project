/* jobs.h - the job table, the job states and the journal (jobs.log).
 *
 * Component: Durability and recovery
 * Owner:     Akbar Axmedov (U2410041)
 *
 * All job records live in ONE table (in jobs.c), and every change of state
 * goes through ONE function: set_state(). It writes the change to jobs.log
 * first and only then changes the table. Nobody writes job->state = ...
 * anywhere else.
 *
 * LOCKING: the server has one mutex, table_lock. Every function below that
 * says "lock held" must be called between pthread_mutex_lock(&table_lock) and
 * pthread_mutex_unlock(&table_lock).
 */
#ifndef JOBS_H
#define JOBS_H

#include <pthread.h>
#include "protocol.h"

/* The five states of Details 1 (KILLED comes in two kinds). */
enum job_state {
    ST_QUEUED,
    ST_RUNNING,
    ST_DONE,            /* value = exit code */
    ST_KILLED_TIMEOUT,
    ST_KILLED_SIGNAL,   /* value = signal number */
    ST_CANCELLED
};

struct job {
    int  number;            /* the 7 in T14-7 */
    char id[ID_MAX];        /* "T14-7" */
    char *command;          /* the shell command, as the client typed it */
    int  timeout;           /* seconds */
    int  priority;          /* 0 (lowest, the default) .. 9 (highest) */
    long submitted;         /* time(NULL) when it was submitted: used for aging */
    enum job_state state;
    int  value;             /* exit code (DONE) or signal number (KILLED SIGNAL) */
    int  worker;            /* which worker runs it (only while RUNNING), else -1.
                               Kept in memory only: after a restart nothing runs. */
};

/* The one lock of the server: job table, worker list and journal. */
extern pthread_mutex_t table_lock;

/* At start, before any thread exists: make out/, replay jobs.log, open it
 * for writing, and put every RUNNING job back to QUEUED.
 * Tells how many jobs came back and how many were requeued. 0 or -1. */
int jobs_recover(const char *journal_path, int *recovered, int *requeued);

/* lock held. A new QUEUED job. Its SUBMIT line is on the disk when this
 * returns. Returns the job, or NULL if it could not be written. */
struct job *jobs_submit(const char *command, int timeout, int priority);

/* lock held. The job with this id, or NULL if we never issued it. */
struct job *jobs_find(const char *id);

/* lock held. Job number n (1, 2, ...), or NULL. jobs_count() is the highest n. */
struct job *jobs_get(int n);
int jobs_count(void);

/* lock held. THE one function that changes a job's state:
 * journal first, then the table. Returns 0, or -1 (then nothing changed). */
int set_state(struct job *j, enum job_state state, int value);

/* lock held. A RUNNING job ended: save its output to out/<id>.out, then
 * set its final state. Returns 0 or -1, like set_state(). */
int jobs_finish(struct job *j, enum job_state state, int value,
                const char *output, int length);

/* lock held. Cancel a job. Returns one of: */
#define CANCEL_OK        0   /* it is CANCELLED now */
#define CANCEL_TOO_LATE  1   /* it had already finished */
#define CANCEL_FAILED    2   /* the journal could not be written */
int jobs_cancel(struct job *j);

/* lock held. A worker left: its RUNNING jobs go back to QUEUED.
 * Returns how many jobs were requeued. */
int jobs_requeue_worker(int worker);

/* Is the job finished (DONE, KILLED or CANCELLED)? */
int job_is_finished(const struct job *j);

/* The state as the client prints it after the id: "DONE 0", "KILLED TIMEOUT"... */
void state_text(enum job_state state, int value, char *buf, int size);

/* Read the saved output of a finished job into buf (at most size bytes).
 * No lock needed: a finished job's file never changes. Returns bytes read
 * (0 if there is no file, e.g. a cancelled job). */
int jobs_read_output(const char *id, char *buf, int size);

#endif
