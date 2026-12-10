# Team 14 — job runner (SOC 3010 Operating Systems, term project)

**Team number:** 14 (job ids are `T14-1`, `T14-2`, …)
**Team leader:** Akbar Axmedov (U2410041)

## Who owns what

Every file belongs to exactly one component. The owner is the person the examiner
questions about that code at the fair, and the one who changes it live.

| Component | Owner | Files |
|---|---|---|
| Protocol and client | Axmatov Izzatillo (U2410040) | `src/protocol.h`, `src/net.h`, `src/net.c`, `src/client.c`, `src/requests.h`, `src/requests.c` |
| Scheduler and policy | Anvarov Abdulmajid (U2410033) | `src/scheduler.h`, `src/scheduler.c`, `tests/policy_trace.sh` |
| Worker and limits | Amirshox Axmedov (U2410044) | `src/worker.c` |
| Durability and recovery | Akbar Axmedov (U2410041) | `src/jobs.h`, `src/jobs.c`, `src/journal.h` (the given file, unchanged) |
| Operations and report (team of five: also testing and load) | Alisherov Sarvar (U2410027) | `Makefile`, `src/server.c`, `README.md`, `.gitignore`, `tests/run_rows.sh`, `tests/load8.sh`, `tests/hygiene.sh` |

## Build

```
make            # builds ./server ./worker ./client in this folder
make clean      # removes them
```

Needs only `build-essential` on Ubuntu 22.04 / 24.04.

## Run

```
./server 5000                       # prints: server: listening on port 5000
./worker <server-ip> 5000 [K]       # prints: worker: connected to <server-ip>:5000, K=<K>
./client <server-ip> 5000 submit "echo hello" 10 [priority]   # prints the id, e.g. T14-1
./client <server-ip> 5000 status T14-1    # T14-1 DONE 0
./client <server-ip> 5000 fetch  T14-1    # hello
./client <server-ip> 5000 cancel T14-1    # T14-1 ALREADY FINISHED
```

| Client verb | Prints (first line of standard output) | Exit code |
|---|---|---|
| `submit "<cmd>" <timeout> [priority]` | the new id | 0 |
| `status <id>` | `<id> QUEUED` / `RUNNING` / `DONE <code>` / `KILLED TIMEOUT` / `KILLED SIGNAL <n>` / `CANCELLED` | 0 |
| `cancel <id>` | `<id> CANCELLED`, or `<id> ALREADY FINISHED` | 0 / 1 |
| `fetch <id>` | the job's output, byte for byte; if not finished: nothing, and `<id> NOT FINISHED` on stderr | 0 / 1 |
| any verb, unknown id | `<id> UNKNOWN` | 2 |
| server unreachable | `client: cannot connect to <host>:<port>` on stderr | 3 |
| bad arguments, other errors | a message on stderr | 1 |

### Two machines (required at the fair)

1. On the server machine: `ip a` and read the `inet` address of the network interface
   (not `lo`), for example `192.168.1.23`. Start `./server 5000` there.
2. On the worker machine: `./worker 192.168.1.23 5000 1` — never `127.0.0.1`.
3. Clients can run on either machine, with the server's address.

Two virtual machines on one laptop (bridged networking) are accepted too (Details 2 §6).

## How it works (one paragraph per component)

- **Protocol and client.** Every message is one text line ending in `\n`, read in a loop
  (`net_read_line`). A job's output is the only binary data: it travels as a byte count in
  the header line followed by exactly that many bytes. The full message list is at the top of
  `src/protocol.h`. One client request per TCP connection.
- **Server.** One process with one thread per connection (`src/server.c`), so a silent
  client never blocks anyone. The first line tells a worker (`HELLO <K>`) from a client.
  One mutex (`table_lock`) protects the job table, the worker list and the journal.
- **Scheduler and policy: priority with aging.** The highest effective priority runs first:
  `effective = priority + seconds waited / 5`, at most 9. On a tie the older job wins.
  A priority-0 job reaches 9 after 45 s and then beats every newer job, so nobody starves.
  Every dispatch prints a trace line. Run `tests/policy_trace.sh` to get one.
- **Worker and limits.** `run_job()` is the only `fork()`. The job runs `/bin/sh -c <cmd>`
  in its own process group, with stdout and stderr in one pipe. A watcher thread per job
  collects the output, kills the whole group (`kill(-pid, SIGKILL)`) when the timeout
  fires, reaps it with `waitpid`, and reports what really happened.
- **Durability and recovery.** Every change is first appended to `jobs.log` (and fsync'ed),
  then applied to the table, then answered. At start the server replays `jobs.log`, puts
  RUNNING jobs back to QUEUED, and continues with the next id. Each finished job's output is
  in `out/<id>.out`. When a worker leaves (BYE, crash or `kill -9`), the jobs it was still
  running go back to the queue and run again on the next free worker.

### Limits we chose

- `fetch` returns at most the first **64 KiB** of a job's output (the rest is read and dropped).
- A command is at most 3900 bytes (it must fit in one journal line of 4095 bytes).
- A worker runs at most 64 jobs at once (K ≤ 64).
- A cancelled job has no output: `fetch` prints nothing and exits 0.
- A job is over when its shell has exited **and** its output pipe is closed. So
  `sleep 50 & echo hi` stays RUNNING while the background `sleep` runs, and a timeout kills
  the whole process group, background children included.
- On SIGTERM a worker kills its running jobs; they are reported as `KILLED SIGNAL 9`.
  If the worker loses the server, it does the same and exits (restart it by hand).

### `jobs.log` line format

```
SUBMIT <id> <timeout> <priority> <submit-time> <command>
STATE <id> QUEUED | RUNNING | DONE <code> | KILLED TIMEOUT | KILLED SIGNAL <n> | CANCELLED
```

## Tests

```
tests/run_rows.sh        # rows 1-13 of the spec, unattended (deletes jobs.log and out/)
tests/load8.sh [host] [port]      # eight clients at once
tests/hygiene.sh         # zombies, open descriptors before/after 100 jobs, journal.h unchanged
tests/policy_trace.sh    # a trace that shows priority and aging at work
```

`PORT=5050 tests/run_rows.sh` uses another port. Logs go to `tests/logs/`.

## Preparing for the fair

Each file starts with a comment block naming its component and owner. Lines the examiner is
likely to ask about are marked `FAIR:` — run `grep -n FAIR src/*.c` to find yours.
