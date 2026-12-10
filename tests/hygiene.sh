#!/bin/bash
# hygiene.sh - the zombie and descriptor checks, plus "journal.h unchanged".
#
# Component: Operations and report (testing and load)
# Owner:     Alisherov Sarvar (U2410027)
#
# It starts its own server and worker (K=2) in a temporary folder, so your
# jobs.log is not touched, then checks:
#   1. src/journal.h is byte for byte the file we were given;
#   2. open descriptors of server and worker are the same before and after
#      100 "echo hi" jobs, plus timeouts and cancels (the paths that close
#      pipes and connections differently);
#   3. no zombie children under the worker, none under the server;
#   4. SIGTERM: worker and server both exit within 2 s, and no job is left.
#
# Usage:  tests/hygiene.sh           PORT=5052 tests/hygiene.sh

cd "$(dirname "$0")/.." || exit 1
REPO=$(pwd)
PORT=${PORT:-5052}
C="$REPO/client 127.0.0.1 $PORT"
WORK=$(mktemp -d)
FAILED=0

check() {       # check <description> <0 = pass>
    if [ "$2" -eq 0 ]; then echo "PASS  $1"; else echo "FAIL  $1"; FAILED=$((FAILED + 1)); fi
}
fds()     { ls /proc/"$1"/fd | wc -l; }
zombies() { ps -o stat= --ppid "$1" | grep -c '^Z'; }
gone()    { local s; s=$(ps -o stat= -p "$1"); [ -z "$s" ] || [ "${s:0:1}" = Z ]; }

# 1. journal.h unchanged (sha256 of the file given on eClass)
GIVEN=b325c2742f6915d1e1e4f9fb558f73469fb5f141337f348a5d5ca93768b57998
[ "$(sha256sum src/journal.h | cut -d' ' -f1)" = "$GIVEN" ]
check "src/journal.h is the given file, unchanged" $?

make -s || exit 1
cd "$WORK" || exit 1
"$REPO/server" "$PORT" > server.log 2>&1 &
SERVER=$!
"$REPO/worker" 127.0.0.1 "$PORT" 2 > worker.log 2>&1 &
WORKER=$!
sleep 1

# 2. descriptors before and after
S_BEFORE=$(fds $SERVER)
W_BEFORE=$(fds $WORKER)
for i in $(seq 1 100); do
    LAST=$($C submit "echo hi" 10)
done
for i in 1 2 3; do                           # three timeouts
    T=$($C submit "sleep 50" 1)
done
for i in 1 2 3; do                           # three cancels (queued or running)
    X=$($C submit "sleep 40" 30)
    $C cancel "$X" > /dev/null
done
for t in $(seq 1 60); do                     # wait until everything is finished
    [ "$($C status "$LAST")" = "$LAST DONE 0" ] &&
        [ "$($C status "$T")" = "$T KILLED TIMEOUT" ] && break
    sleep 0.5
done
sleep 1
S_AFTER=$(fds $SERVER)
W_AFTER=$(fds $WORKER)
[ "$S_BEFORE" -eq "$S_AFTER" ]
check "server open descriptors: $S_BEFORE before, $S_AFTER after 106 jobs" $?
[ "$W_BEFORE" -eq "$W_AFTER" ]
check "worker open descriptors: $W_BEFORE before, $W_AFTER after 106 jobs" $?

# 3. zombies
ZW=$(zombies $WORKER)
ZS=$(zombies $SERVER)
[ "$ZW" -eq 0 ] && [ "$ZS" -eq 0 ]
check "no zombie children (worker: $ZW, server: $ZS)" $?

# 4. SIGTERM with a job running
$C submit "sleep 45" 60 > /dev/null
sleep 1
kill -TERM $WORKER
for i in $(seq 1 20); do gone $WORKER && break; sleep 0.1; done
gone $WORKER
check "worker exits within 2 s of SIGTERM" $?
kill -TERM $SERVER
for i in $(seq 1 20); do gone $SERVER && break; sleep 0.1; done
gone $SERVER
check "server exits within 2 s of SIGTERM" $?
wait 2>/dev/null
[ -z "$(pgrep -xf 'sleep 45'; pgrep -xf 'sleep 50'; pgrep -xf 'sleep 40')" ]
check "no job left running after the worker stopped" $?

cd "$REPO" && rm -rf "$WORK"
echo
echo "$FAILED check(s) failed"
exit $FAILED
