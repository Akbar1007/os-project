# Makefile - "make" builds server, worker and client in this folder.
#
# Component: Operations and report
# Owner:     Alisherov Sarvar (U2410027)
#
# make reads a target, the files it depends on, and the command that builds
# it. The command lines MUST start with a TAB. A target is rebuilt when one
# of its files (also a header!) is newer than the program.

CC      = gcc
CFLAGS  = -Wall -Wextra -g -pthread

COMMON  = src/net.c src/net.h src/protocol.h

all: server worker client

server: src/server.c src/requests.c src/jobs.c src/scheduler.c $(COMMON) \
        src/requests.h src/jobs.h src/scheduler.h src/journal.h
	$(CC) $(CFLAGS) -o server src/server.c src/requests.c src/jobs.c src/scheduler.c src/net.c

worker: src/worker.c $(COMMON)
	$(CC) $(CFLAGS) -o worker src/worker.c src/net.c

client: src/client.c $(COMMON)
	$(CC) $(CFLAGS) -o client src/client.c src/net.c

# make test: build, then run rows 1-13 of the spec
test: all
	./tests/run_rows.sh

# make hygiene: the zombie and descriptor checks
hygiene: all
	./tests/hygiene.sh

# make trace: the policy trace for the report
trace: all
	./tests/policy_trace.sh

clean:
	rm -f server worker client

.PHONY: all test hygiene trace clean
