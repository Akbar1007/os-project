/* requests.c - the server's side of the four client verbs.
 *
 * Component: Protocol and client
 * Owner:     Axmatov Izzatillo (U2410040)
 *
 * One client connection = one request line = one answer (see protocol.h).
 * Each function below: check the request, then under table_lock ask jobs.c,
 * copy what we need, unlock, and only then answer the client. We never talk
 * to a client while holding the lock: a slow client must not stop the others.
 *
 * FAIR questions this file answers:
 *   "Where is the answer sent only after the journal has the job?"
 *       -> do_submit(): jobs_submit() returns after the SUBMIT line is on the
 *          disk; net_send_line(fd, "OK ...") comes after it.
 *   "A client sends garbage / a bad timeout?" -> it gets "ERR <reason>".
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "requests.h"
#include "jobs.h"
#include "net.h"
#include "scheduler.h"

/* SUBMIT <timeout> <priority> <command> */
static void do_submit(int fd, const char *line)
{
    int timeout, priority, pos = 0;
    const char *command;
    char id[ID_MAX];
    struct job *j;

    /* %n stores how many characters were read so far: the command starts
     * right after the single space that follows the priority. */
    if (sscanf(line, "SUBMIT %d %d%n", &timeout, &priority, &pos) != 2 ||
        line[pos] != ' ') {
        net_send_line(fd, "ERR usage: SUBMIT <timeout> <priority> <command>");
        return;
    }
    command = line + pos + 1;

    if (timeout < TIMEOUT_MIN || timeout > TIMEOUT_MAX) {
        net_send_line(fd, "ERR timeout must be %d..%d seconds", TIMEOUT_MIN, TIMEOUT_MAX);
        return;
    }
    if (priority < PRIORITY_MIN || priority > PRIORITY_MAX) {
        net_send_line(fd, "ERR priority must be %d..%d", PRIORITY_MIN, PRIORITY_MAX);
        return;
    }
    if (command[0] == '\0' || strlen(command) > CMD_MAX) {
        net_send_line(fd, "ERR command must be 1..%d bytes", CMD_MAX);
        return;
    }

    pthread_mutex_lock(&table_lock);
    j = jobs_submit(command, timeout, priority);    /* FAIR: journaled here */
    if (j != NULL) {
        snprintf(id, sizeof id, "%s", j->id);
        printf("server: job %s accepted (timeout %d s, priority %d): %s\n",
               id, timeout, priority, command);
        dispatch();                     /* maybe a worker is free right now */
    }
    pthread_mutex_unlock(&table_lock);

    if (j == NULL)
        net_send_line(fd, "ERR the job could not be saved");
    else
        net_send_line(fd, "OK %s", id); /* FAIR: answered only after the journal */
}

/* STATUS <id> */
static void do_status(int fd, const char *id)
{
    char text[64];
    struct job *j;

    pthread_mutex_lock(&table_lock);
    j = jobs_find(id);
    if (j != NULL)
        state_text(j->state, j->value, text, sizeof text);
    pthread_mutex_unlock(&table_lock);

    if (j == NULL)
        net_send_line(fd, "UNKNOWN %s", id);
    else
        net_send_line(fd, "OK %s %s", id, text);
}

/* CANCEL <id> */
static void do_cancel(int fd, const char *id)
{
    struct job *j;
    int result = CANCEL_FAILED;

    pthread_mutex_lock(&table_lock);
    j = jobs_find(id);
    if (j != NULL)
        result = jobs_cancel(j);        /* journals CANCELLED, tells the worker */
    pthread_mutex_unlock(&table_lock);

    if (j == NULL)
        net_send_line(fd, "UNKNOWN %s", id);
    else if (result == CANCEL_OK) {
        printf("server: job %s cancelled\n", id);
        net_send_line(fd, "OK %s CANCELLED", id);
    } else if (result == CANCEL_TOO_LATE)
        net_send_line(fd, "FINISHED %s", id);
    else
        net_send_line(fd, "ERR the cancel could not be saved");
}

/* FETCH <id> */
static void do_fetch(int fd, const char *id)
{
    struct job *j;
    int finished = 0, length;
    char *output;

    pthread_mutex_lock(&table_lock);
    j = jobs_find(id);
    if (j != NULL)
        finished = job_is_finished(j);
    pthread_mutex_unlock(&table_lock);

    if (j == NULL) {
        net_send_line(fd, "UNKNOWN %s", id);
        return;
    }
    if (!finished) {
        net_send_line(fd, "NOTFINISHED %s", id);
        return;
    }

    /* The output may hold anything, so it is not a line: we send its length
     * first, then exactly that many bytes. That is how the answer ends. */
    output = malloc(OUTPUT_MAX);
    if (output == NULL) {
        net_send_line(fd, "ERR out of memory");
        return;
    }
    length = jobs_read_output(id, output, OUTPUT_MAX);
    if (net_send_line(fd, "DATA %d", length) == 0)
        net_send_all(fd, output, length);
    free(output);
}

void handle_client_request(int fd, char *line)
{
    char id[ID_MAX];

    if (strncmp(line, "SUBMIT ", 7) == 0) {
        do_submit(fd, line);
        return;
    }

    /* The other three verbs carry exactly one id. %31s: at most 31 chars. */
    if (sscanf(line, "STATUS %31s", id) == 1)
        do_status(fd, id);
    else if (sscanf(line, "CANCEL %31s", id) == 1)
        do_cancel(fd, id);
    else if (sscanf(line, "FETCH %31s", id) == 1)
        do_fetch(fd, id);
    else
        net_send_line(fd, "ERR unknown request");
}
