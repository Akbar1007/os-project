#!/bin/bash
# load8.sh - starts EIGHT clients at the same moment against a running server,
# then waits until all eight jobs are finished. Good for the fair: "start
# eight clients at once".
#
# Component: Operations and report (testing and load)
# Owner:     Alisherov Sarvar (U2410027)
#
# Usage:  tests/load8.sh [host] [port] [command] [timeout]
#         tests/load8.sh 192.168.1.23 5000 "sleep 2" 10      (these are the defaults,
#                                                             with host 127.0.0.1)

cd "$(dirname "$0")/.." || exit 1

HOST=${1:-127.0.0.1}
PORT=${2:-5000}
CMD=${3:-sleep 2}
TIMEOUT=${4:-10}
C="./client $HOST $PORT"
OUT=$(mktemp -d)

echo "starting 8 clients at once: submit \"$CMD\" $TIMEOUT"
START=$(date +%s%N)
for i in 1 2 3 4 5 6 7 8; do
    $C submit "$CMD" "$TIMEOUT" > "$OUT/$i" 2>&1 &   # & = all eight run in parallel
done
wait                                                  # until every client has its answer
END=$(date +%s%N)

IDS=$(cat "$OUT"/*)
echo "answers after $(( (END - START) / 1000000 )) ms:"
echo "$IDS" | sed 's/^/  /'
rm -rf "$OUT"

if [ "$(echo "$IDS" | grep -c '^T14-[0-9]*$')" -ne 8 ]; then
    echo "not eight ids: is the server running on $HOST:$PORT?"
    exit 1
fi

echo "waiting for the jobs to finish..."
for t in $(seq 1 120); do
    LEFT=0
    for id in $IDS; do
        case "$($C status "$id")" in
            *QUEUED|*RUNNING) LEFT=$((LEFT + 1)) ;;
        esac
    done
    [ $LEFT -eq 0 ] && break
    sleep 1
done

for id in $IDS; do
    echo "  $($C status "$id")"
done
