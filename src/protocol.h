/* protocol.h - every message between client, server and worker, on one page.
 *
 * Component: Protocol and client
 * Owner:     Axmatov Izzatillo (U2410040)
 *
 * THE RULES
 *   1. Every message is ONE line of text that ends in '\n'.
 *   2. A line is read in a loop until the '\n' arrives (net_read_line), because
 *      one write() on one side is not one read() on the other side.
 *   3. A job's output is the only thing that is not a line: it may hold many
 *      lines, or end without '\n'. So it is sent as a header line that says how
 *      many bytes follow, then exactly that many raw bytes (net_read_exact).
 *
 * CLIENT -> SERVER   (one request per connection; the server answers and closes)
 *
 *   request                                  answers
 *   SUBMIT <timeout> <priority> <command>    OK <id>              | ERR <reason>
 *   STATUS <id>                              OK <id> <state>      | UNKNOWN <id>
 *   CANCEL <id>                              OK <id> CANCELLED    | FINISHED <id>
 *                                            | UNKNOWN <id>       | ERR <reason>
 *   FETCH <id>                               DATA <n>  + n bytes  | NOTFINISHED <id>
 *                                            | UNKNOWN <id>
 *   (anything else)                          ERR <reason>
 *
 *   <command> is the rest of the line: it may contain spaces and quotes.
 *   <state> is one of: QUEUED | RUNNING | DONE <code> | KILLED TIMEOUT
 *                      | KILLED SIGNAL <n> | CANCELLED
 *
 * WORKER -> SERVER   (the worker connects to the server and stays connected)
 *
 *   HELLO <K>                            first line: "I am a worker with K slots"
 *   RESULT <id> <how> <number> <n>       a job ended, n bytes of its output follow.
 *                                        <how> <number> is one of:
 *                                          EXIT <code>   it exited by itself
 *                                          TIMEOUT 0     we killed it: time was up
 *                                          CANCELLED 0   we killed it: cancel
 *                                          SIGNAL <n>    killed by signal n otherwise
 *   BYE                                  the worker is leaving
 *
 * SERVER -> WORKER
 *
 *   RUN <id> <timeout> <command>         start this job (the worker has a free slot)
 *   CANCEL <id>                          kill this job
 *
 * Every RUN gets exactly one RESULT back. That is how the server counts free slots.
 */
#ifndef PROTOCOL_H
#define PROTOCOL_H

#define TEAM_PREFIX  "T14-"     /* every job id starts with our team number */

#define MSG_MAX      4096       /* longest protocol line, with its '\n' */
#define CMD_MAX      3900       /* longest command: it must fit in one journal line */
#define ID_MAX       32         /* longest job id we store, with its '\0' */
#define OUTPUT_MAX   65536      /* we keep the first 64 KiB of a job's output */

#define TIMEOUT_MIN  1          /* seconds */
#define TIMEOUT_MAX  1000000
#define PRIORITY_MIN 0          /* the default: never jumps the queue */
#define PRIORITY_MAX 9          /* the highest */
#define K_MAX        64         /* at most 64 jobs at once on one worker */

#endif
