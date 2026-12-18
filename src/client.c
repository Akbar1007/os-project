/* client.c - one request, one answer, exit.
 *
 * Component: Protocol and client
 * Owner:     Axmatov Izzatillo (U2410040)
 *
 * Usage:
 *   ./client <host> <port> submit "<command>" <timeout> [priority]
 *   ./client <host> <port> status <id>
 *   ./client <host> <port> cancel <id>
 *   ./client <host> <port> fetch  <id>
 *
 * The test script compares the FIRST LINE of standard output and the EXIT
 * CODE, so both follow Details 1 §5.3 exactly:
 *   0  it worked
 *   1  cancel: ALREADY FINISHED / fetch: NOT FINISHED / any other error
 *   2  the server never issued that id (UNKNOWN)
 *   3  cannot connect to the server
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "net.h"
#include "protocol.h"

#define EXIT_NO       1
#define EXIT_UNKNOWN  2
#define EXIT_CONNECT  3

static void usage(void)
{
    fprintf(stderr,
            "usage: client <host> <port> submit \"<command>\" <timeout> [priority]\n"
            "       client <host> <port> status|cancel|fetch <id>\n"
            "exit codes: 0 ok, 1 no or error, 2 unknown id, 3 cannot connect\n");
    exit(EXIT_NO);
}

/* text -> whole number between low and high, or exit with an error. */
static int number_arg(const char *text, int low, int high, const char *what)
{
    char *end;
    long n = strtol(text, &end, 10);

    if (*text == '\0' || *end != '\0' || n < low || n > high) {
        fprintf(stderr, "client: %s must be a whole number %d..%d\n", what, low, high);
        exit(EXIT_NO);
    }
    return (int)n;
}

int main(int argc, char *argv[])
{
    char request[MSG_MAX], answer[MSG_MAX];
    const char *verb;
    int fd, port, length;

    if (argc < 5)
        usage();
    port = number_arg(argv[2], 1, 65535, "port");
    verb = argv[3];

    /* 1. Check the arguments and build the request line (before connecting). */
    if (strcmp(verb, "submit") == 0) {
        const char *command = argv[4];
        int timeout, priority = PRIORITY_MIN;

        if (argc != 6 && argc != 7)
            usage();
        timeout = number_arg(argv[5], TIMEOUT_MIN, TIMEOUT_MAX, "timeout");
        if (argc == 7)
            priority = number_arg(argv[6], PRIORITY_MIN, PRIORITY_MAX, "priority");
        if (command[0] == '\0' || strlen(command) > CMD_MAX ||
            strchr(command, '\n') != NULL) {
            fprintf(stderr, "client: the command must be one line of 1..%d bytes\n", CMD_MAX);
            return EXIT_NO;
        }
        snprintf(request, sizeof request, "SUBMIT %d %d %s", timeout, priority, command);
    } else if (strcmp(verb, "status") == 0 || strcmp(verb, "cancel") == 0 ||
               strcmp(verb, "fetch") == 0) {
        const char *id = argv[4];

        if (argc != 5)
            usage();
        if (id[0] == '\0' || strlen(id) >= ID_MAX || strpbrk(id, " \t\r\n") != NULL) {
            /* such an id could never have been issued */
            printf("%s UNKNOWN\n", id);
            return EXIT_UNKNOWN;
        }
        if (strcmp(verb, "status") == 0)
            snprintf(request, sizeof request, "STATUS %s", id);
        else if (strcmp(verb, "cancel") == 0)
            snprintf(request, sizeof request, "CANCEL %s", id);
        else
            snprintf(request, sizeof request, "FETCH %s", id);
    } else {
        usage();
    }

    /* 2. Connect, send the request, read the answer line. */
    fd = net_connect(argv[1], port);
    if (fd < 0) {
        fprintf(stderr, "client: cannot connect to %s:%s\n", argv[1], argv[2]);
        return EXIT_CONNECT;
    }
    if (net_send_line(fd, "%s", request) != 0 ||
        net_read_line(fd, answer, sizeof answer) < 0) {
        fprintf(stderr, "client: no answer from the server\n");
        close(fd);
        return EXIT_NO;
    }

    /* 3. Turn the answer into exactly what Details 1 §5.3 prints. */
    if (strncmp(answer, "UNKNOWN ", 8) == 0) {         /* UNKNOWN <id> */
        printf("%s UNKNOWN\n", answer + 8);
        close(fd);
        return EXIT_UNKNOWN;
    }
    if (strncmp(answer, "OK ", 3) == 0) {
        /* submit: "OK T14-7"            -> T14-7
         * status: "OK T14-7 DONE 0"     -> T14-7 DONE 0
         * cancel: "OK T14-7 CANCELLED"  -> T14-7 CANCELLED */
        printf("%s\n", answer + 3);
        close(fd);
        return 0;
    }
    if (strncmp(answer, "FINISHED ", 9) == 0) {        /* cancel came too late */
        printf("%s ALREADY FINISHED\n", answer + 9);
        close(fd);
        return EXIT_NO;
    }
    if (strncmp(answer, "NOTFINISHED ", 12) == 0) {    /* fetch too early */
        fprintf(stderr, "%s NOT FINISHED\n", answer + 12);  /* nothing on stdout */
        close(fd);
        return EXIT_NO;
    }
    if (sscanf(answer, "DATA %d", &length) == 1 && length >= 0 && length <= OUTPUT_MAX) {
        /* fetch: exactly <length> bytes follow - that is how the answer ends */
        char *output = malloc(length + 1);

        if (output == NULL || net_read_exact(fd, output, length) != 0) {
            fprintf(stderr, "client: the output was cut off\n");
            free(output);
            close(fd);
            return EXIT_NO;
        }
        fwrite(output, 1, length, stdout);  /* byte for byte, nothing added */
        free(output);
        close(fd);
        return 0;
    }

    /* "ERR <reason>" or something we do not understand */
    fprintf(stderr, "client: server says: %s\n", answer);
    close(fd);
    return EXIT_NO;
}
