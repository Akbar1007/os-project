#!/bin/bash
# policy_trace.sh - a real trace that shows the policy (priority with aging)
# doing what we claim. Its output is the trace for section 3 of the report.
#
# Component: Scheduler and policy
# Owner:     Anvarov Abdulmajid (U2410033)
#
# One worker with K=1, so jobs wait in the queue and the order is visible:
#   t=0   X  "sleep 12"   priority 9   runs at once, keeps the worker busy 12 s
#   t=0   L  "echo low"   priority 0   waits
#   t=11  P1 "echo one"   priority 1   waits
#   t=11  P5 "echo five"  priority 5   waits
# At t=12 the worker is free. Effective priorities (priority + waited/5):
#   L  = 0 + 12/5 = 2     P1 = 1 + 1/5 = 1     P5 = 5 + 1/5 = 5
# Expected order: X, P5 (highest priority), L, P1.
# L runs before P1 only because of AGING: without it, L (0) loses to P1 (1)
# - and would keep losing as long as higher jobs arrive: starvation.
#
# Usage:  tests/policy_trace.sh        PORT=5053 tests/policy_trace.sh
# It runs in a temporary folder, so your jobs.log is not touched.

cd "$(dirname "$0")/.." || exit 1
REPO=$(pwd)
PORT=${PORT:-5053}
C="$REPO/client 127.0.0.1 $PORT"
WORK=$(mktemp -d)

make -s || exit 1
cd "$WORK" || exit 1
"$REPO/server" "$PORT" > server.log 2>&1 &
SERVER=$!
"$REPO/worker" 127.0.0.1 "$PORT" 1 > worker.log 2>&1 &
WORKER=$!
sleep 1

X=$($C submit "sleep 12" 20 9)
L=$($C submit "echo low" 10 0)
echo "t=0   submitted X=$X (priority 9, sleep 12) and L=$L (priority 0)"
sleep 11
P1=$($C submit "echo one" 10 1)
P5=$($C submit "echo five" 10 5)
echo "t=11  submitted P1=$P1 (priority 1) and P5=$P5 (priority 5)"
sleep 3

echo
echo "Rule: effective priority = priority + seconds waited / 5, at most 9;"
echo "      the highest runs next, and on a tie the older job wins."
echo
echo "The server's dispatch decisions (the trace):"
grep "sent to worker" server.log | sed 's/^/  /'

ORDER=$(grep "sent to worker" server.log | awk '{print $3}' | tr '\n' ' ')
EXPECTED="$X $P5 $L $P1 "
echo
if [ "$ORDER" = "$EXPECTED" ]; then
    echo "PASS  order $ORDER= X, P5, L, P1: priority first, and aging lifted L over P1"
    RC=0
else
    echo "FAIL  order $ORDER, expected $EXPECTED"
    RC=1
fi

kill -TERM $WORKER $SERVER 2>/dev/null
wait 2>/dev/null
cd "$REPO" && rm -rf "$WORK"
exit $RC
