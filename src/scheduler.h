/* scheduler.h - the workers, their free slots, the policy and the dispatch.
 *
 * Component: Scheduler and policy
 * Owner:     Anvarov Abdulmajid (U2410033)
 *
 * POLICY: priority with aging.
 *   effective priority = priority + (seconds waited / AGING_STEP_SEC), at most 9
 *   The QUEUED job with the highest effective priority runs next.
 *   On a tie, the older job (smaller id number) wins.
 *
 *   Without aging, a priority-0 job starves while higher jobs keep coming.
 *   With aging it gains 1 every AGING_STEP_SEC seconds, reaches 9 after
 *   9 * AGING_STEP_SEC seconds, and then wins every tie because it is older.
 */
#ifndef SCHEDULER_H
#define SCHEDULER_H

#include "jobs.h"

#define AGING_STEP_SEC 5    /* +1 priority for every 5 s of waiting.
                               Make it huge (e.g. 1000000) to switch aging off. */
#define MAX_WORKERS    64

/* Runs in the connection's thread for as long as the worker stays connected.
 * hello is the worker's first line ("HELLO <K>"). The caller closes fd. */
void worker_session(int fd, const char *hello);

/* lock held. While some worker has a free slot and some job is QUEUED:
 * pick the job (the policy), mark it RUNNING, send it to that worker.
 * Called after every event that can change the answer: a submit, a result,
 * a worker joining or leaving. */
void dispatch(void);

/* lock held. Tell worker number w to kill job id. */
void scheduler_send_cancel(int w, const char *id);

#endif
