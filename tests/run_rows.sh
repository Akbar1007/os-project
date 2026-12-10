#!/bin/bash
# run_rows.sh - runs rows 1 to 13 of the spec unattended (Details 1 §5.4 and
# Details 2 §4), with the commands exactly as written, and prints PASS or
# FAIL for each row.
#
# Component: Operations and report (testing and load)
# Owner:     Alisherov Sarvar (U2410027)
#
# Usage:  tests/run_rows.sh              (from any folder)
#         PORT=5050 tests/run_rows.sh    (another port)
#
# It works in the repository root, DELETES jobs.log and out/ there (row 13
# asks for that), and keeps the programs' logs in tests/logs/.
# Exit code: the number of rows that failed (0 = all passed).

cd "$(dirname "$0")/.." || exit 1

PORT=${PORT:-5000}
HOST=127.0.0.1
C="./client $HOST $PORT"                 # $C, as in the spec
LOGS=tests/logs
SERVER_PID=
WORKER_PID=
NC_PID=
PASSED=0
FAILED=0

mkdir -p "$LOGS"
: > "$LOGS/server.log"
: > "$LOGS/worker.log"

# ------------------------------------------------------------------ helpers

result() {      # result <row> <description> <0 = pass>
    if [ "$3" -eq 0 ]; then
        echo "PASS  row $1: $2"
        PASSED=$((PASSED + 1))
    else
        echo "FAIL  row $1: $2"
        FAILED=$((FAILED + 1))
    fi
}

start_server() {
    ./server "$PORT" >> "$LOGS/server.log" 2>&1 &
    SERVER_PID=$!
}

start_worker() {
    ./worker "$HOST" "$PORT" 1 >> "$LOGS/worker.log" 2>&1 &
    WORKER_PID=$!
}

first_line() {  # the first line of standard output of a command
    "$@" 2>/dev/null | head -n 1
}

has_exited() {  # has_exited <pid>: gone, or a zombie waiting for us
    local st
    st=$(ps -o stat= -p "$1" 2>/dev/null)
    [ -z "$st" ] || [ "${st:0:1}" = "Z" ]
}

wait_exit() {   # wait_exit <pid> <seconds>: 0 if it exited in time
    local i
    for ((i = 0; i < $2 * 10; i++)); do
        has_exited "$1" && return 0
        sleep 0.1
    done
    return 1
}

wait_done() {   # wait_done <seconds> <id>...: 0 when all are "DONE 0" in time
    local deadline=$((SECONDS + $1)) id all
    shift
    while [ $SECONDS -le $deadline ]; do
        all=1
        for id in "$@"; do
            [ "$(first_line $C status "$id")" = "$id DONE 0" ] || all=0
        done
        [ $all -eq 1 ] && return 0
        sleep 0.5
    done
    return 1
}

fd_count() {    # open descriptors of a process
    ls /proc/"$1"/fd | wc -l
}

cleanup() {
    [ -n "$NC_PID" ] && kill "$NC_PID" 2>/dev/null
    [ -n "$WORKER_PID" ] && kill -TERM "$WORKER_PID" 2>/dev/null
    [ -n "$SERVER_PID" ] && kill -TERM "$SERVER_PID" 2>/dev/null
    wait 2>/dev/null
}
trap cleanup EXIT

# Is something already using the port? (a client that connects means yes)
./client $HOST "$PORT" status T14-1 >/dev/null 2>&1
if [ $? -ne 3 ]; then
    echo "port $PORT is already in use: stop that server or use PORT=..." >&2
    exit 100
fi

rm -f jobs.log
rm -rf out

# ------------------------------------------------------------------- row 1
make > "$LOGS/make.log" 2>&1
start_server
start_worker
sleep 1
ok=1
[ -x server ] && [ -x worker ] && [ -x client ] || ok=0
grep -qx "server: listening on port $PORT" "$LOGS/server.log" || ok=0
grep -qx "worker: connected to $HOST:$PORT, K=1" "$LOGS/worker.log" || ok=0
result 1 "make; three executables; both start lines printed" $((1 - ok))

# ------------------------------------------------------------------- row 2
ID=$($C submit "echo hello" 10)
sleep 2
S=$(first_line $C status "$ID")
F=$($C fetch "$ID")
[[ "$ID" =~ ^T14-[0-9]+$ ]] && [ "$S" = "$ID DONE 0" ] && [ "$F" = "hello" ]
result 2 "echo hello -> $ID; '$S'; fetch '$F'" $?

# ------------------------------------------------------------------- row 3
A=$($C submit "exit 3" 10)
B=$($C submit "ls /nonexistent" 10)
sleep 2
SA=$(first_line $C status "$A")
SB=$(first_line $C status "$B")
FA=$($C fetch "$A"); RA=$?
FB=$($C fetch "$B"); RB=$?
[ "$SA" = "$A DONE 3" ] && [ "$SB" = "$B DONE 2" ] && [ $RA -eq 0 ] && [ $RB -eq 0 ] &&
    [[ "$FB" == *"No such file"* ]]
result 3 "'$SA'; '$SB'; fetch has 'No such file'" $?

# ------------------------------------------------------------------- row 4
ID=$($C submit "sleep 100" 2)
sleep 4
S=$(first_line $C status "$ID")
P=$(pgrep -xf "sleep 100")
[ "$S" = "$ID KILLED TIMEOUT" ] && [ -z "$P" ]
result 4 "'$S'; pgrep 'sleep 100' finds '${P}'" $?

# ------------------------------------------------------------------- row 5
ID=$($C submit "sleep 30" 60)
sleep 1
S1=$(first_line $C status "$ID")
S2=$(first_line $C cancel "$ID")
S3=$(first_line $C status "$ID")
P=$(pgrep -xf "sleep 30")
[ "$S1" = "$ID RUNNING" ] && [ "$S2" = "$ID CANCELLED" ] && [ "$S3" = "$ID CANCELLED" ] && [ -z "$P" ]
result 5 "'$S1'; '$S2'; '$S3'; pgrep 'sleep 30' finds '${P}'" $?

# ------------------------------------------------------------------- row 6
I1=$($C submit "sleep 3" 10)
I2=$($C submit "sleep 3" 10)
I3=$($C submit "sleep 3" 10)
MAX=0
START=$SECONDS
ALL=0
while [ $((SECONDS - START)) -le 12 ]; do
    N=$(pgrep -xfc "sleep 3")
    [ "$N" -gt $MAX ] && MAX=$N
    if [ "$(first_line $C status "$I1")" = "$I1 DONE 0" ] &&
       [ "$(first_line $C status "$I2")" = "$I2 DONE 0" ] &&
       [ "$(first_line $C status "$I3")" = "$I3 DONE 0" ]; then
        ALL=1
        break
    fi
    sleep 0.5
done
[ $MAX -le 1 ] && [ $ALL -eq 1 ]
result 6 "K=1, three 'sleep 3': at most $MAX at once; all DONE 0 within 12 s: $ALL" $?

# ------------------------------------------------------------------- row 7
T0=$(date +%s%N)
CLIENTS=()
for i in 1 2 3 4 5 6 7 8; do
    $C submit "sleep 2" 10 > "$LOGS/row7.$i" &
    CLIENTS+=($!)
done
wait "${CLIENTS[@]}"                     # all eight clients have their answer
T1=$(date +%s%N)
MS=$(( (T1 - T0) / 1000000 ))
IDS=$(cat "$LOGS"/row7.*)
DISTINCT=$(echo "$IDS" | grep -c '^T14-[0-9]*$')
UNIQUE=$(echo "$IDS" | sort -u | grep -c '^T14-')
wait_done 25 $IDS
DONE=$?
[ "$DISTINCT" -eq 8 ] && [ "$UNIQUE" -eq 8 ] && [ $MS -le 2000 ] && [ $DONE -eq 0 ]
result 7 "eight clients at once: $UNIQUE different ids in $MS ms; all DONE 0 within 25 s" $?
rm -f "$LOGS"/row7.*

# ------------------------------------------------------------------- row 8
nc -d $HOST "$PORT" > /dev/null &       # -d: never read stdin, never type
NC_PID=$!
sleep 0.5
T0=$(date +%s%N)
ID=$(timeout 2 $C submit "echo x" 10)
T1=$(date +%s%N)
MS=$(( (T1 - T0) / 1000000 ))
[[ "$ID" =~ ^T14-[0-9]+$ ]] && [ $MS -le 2000 ]
result 8 "a silent nc is connected; submit got '$ID' in $MS ms" $?
kill $NC_PID 2>/dev/null
wait $NC_PID 2>/dev/null
NC_PID=

# ------------------------------------------------------------------- row 9
OUT=$($C status T12-99999)
RC=$?
[ "$OUT" = "T12-99999 UNKNOWN" ] && [ $RC -eq 2 ]
result 9 "'$OUT', exit code $RC" $?

# ------------------------------------------------------------------ row 10
ZOMBIES=$(ps -o pid,ppid,stat,comm --ppid "$WORKER_PID" | awk 'NR > 1 && $3 ~ /^Z/' | wc -l)
[ "$ZOMBIES" -eq 0 ]
result 10 "children of the worker in state Z: $ZOMBIES" $?

# ------------------------------------------------------------------ row 11
sleep 0.5
SB=$(fd_count $SERVER_PID)
WB=$(fd_count $WORKER_PID)
for i in $(seq 1 100); do
    LAST=$($C submit "echo hi" 10)
done
wait_done 60 "$LAST"
sleep 0.5
SA=$(fd_count $SERVER_PID)
WA=$(fd_count $WORKER_PID)
[ "$SB" -eq "$SA" ] && [ "$WB" -eq "$WA" ]
result 11 "open fds before/after 100 jobs: server $SB/$SA, worker $WB/$WA" $?

# ------------------------------------------------------------------ row 12
ID=$($C submit "sleep 30" 60)
sleep 1
kill -TERM "$WORKER_PID"
sleep 2
S=$(first_line $C status "$ID")
P=$(pgrep -xf "sleep 30")
WORKER_GONE=0
has_exited "$WORKER_PID" && WORKER_GONE=1
wait "$WORKER_PID" 2>/dev/null
WORKER_PID=
OLD_SERVER=$SERVER_PID
LISTEN_BEFORE=$(grep -c "server: listening on port $PORT" "$LOGS/server.log")
kill -TERM "$OLD_SERVER"
start_server                             # "./server 5000 again at once"
SERVER_GONE=0
wait_exit "$OLD_SERVER" 2 && SERVER_GONE=1
wait "$OLD_SERVER" 2>/dev/null
sleep 1
LISTEN_AFTER=$(grep -c "server: listening on port $PORT" "$LOGS/server.log")
IN_USE=$(grep -c "Address already in use" "$LOGS/server.log")
NEW_ALIVE=0
has_exited "$SERVER_PID" || NEW_ALIVE=1
[ "$S" = "$ID KILLED SIGNAL 9" ] && [ -z "$P" ] && [ $WORKER_GONE -eq 1 ] &&
    [ $SERVER_GONE -eq 1 ] && [ $NEW_ALIVE -eq 1 ] && [ "$IN_USE" -eq 0 ] &&
    [ "$LISTEN_AFTER" -eq $((LISTEN_BEFORE + 1)) ]
result 12 "'$S'; sleep 30 left: '${P}'; worker exited: $WORKER_GONE; server exited in 2 s: $SERVER_GONE; new server up: $NEW_ALIVE" $?

# ------------------------------------------------------------------ row 13
kill -TERM "$SERVER_PID"
wait "$SERVER_PID" 2>/dev/null
rm -f jobs.log                           # "Delete jobs.log"
start_server
start_worker
A=$($C submit "echo a" 10)
sleep 2
B=$($C submit "sleep 4" 20)
CC=$($C submit "echo c" 10)
sleep 1
kill -9 "$SERVER_PID"
kill -TERM "$WORKER_PID"
wait "$SERVER_PID" "$WORKER_PID" 2>/dev/null       # "when both have exited"
start_server
start_worker
sleep 12
SA=$(first_line $C status "$A")
SB=$(first_line $C status "$B")
SC=$(first_line $C status "$CC")
FA=$($C fetch "$A")
FC=$($C fetch "$CC")
D=$($C submit "echo d" 10)
[ "$SA" = "$A DONE 0" ] && [ "$SB" = "$B DONE 0" ] && [ "$SC" = "$CC DONE 0" ] &&
    [ "$FA" = "a" ] && [ "$FC" = "c" ] && [[ "$D" =~ ^T14-[0-9]+$ ]] &&
    [ "$D" != "$A" ] && [ "$D" != "$B" ] && [ "$D" != "$CC" ]
result 13 "after kill -9: '$SA'; '$SB'; '$SC'; fetch '$FA' '$FC'; new id $D" $?

# ------------------------------------------------------------------ summary
echo
echo "$PASSED passed, $FAILED failed (logs in $LOGS/)"
exit $FAILED
