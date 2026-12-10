/* requests.h - the server's side of the four client verbs.
 *
 * Component: Protocol and client
 * Owner:     Axmatov Izzatillo (U2410040)
 */
#ifndef REQUESTS_H
#define REQUESTS_H

/* Answer one client request. line is the request (the client's first line,
 * without '\n'). The caller closes fd afterwards. */
void handle_client_request(int fd, char *line);

#endif
