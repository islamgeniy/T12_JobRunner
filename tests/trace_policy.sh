#!/bin/bash
#
# trace_policy.sh - a real run that shows priority with aging working.
# Run from the repository root, after make:  bash tests/trace_policy.sh
# The server log is left in /tmp/trace_server.log.
#
# Phase 1 (priority): one slot busy, three priority-0 jobs queued, then one
#   priority-9 job: the priority-9 job is dispatched first.
# Phase 2 (aging): a priority-0 job waits ~16 s (eff = 0 + 16/5 = 3), a newer
#   priority-2 job waits ~3 s (eff = 2): the older low job is dispatched first.
#   Without aging the priority-2 job would win.

source tests/lib.sh

rm -rf jobs.log out
./server $PORT > /tmp/trace_server.log 2>&1 &
SERVER_PID=$!
sleep 1
start_worker 1

# Phase 1
$C submit "sleep 4" 20 0 > /dev/null      # takes the only slot
sleep 0.5
$C submit "echo low-1" 10 0 > /dev/null
$C submit "echo low-2" 10 0 > /dev/null
$C submit "echo low-3" 10 0 > /dev/null
$C submit "echo high" 10 9 > /dev/null
sleep 6

# Phase 2
$C submit "sleep 16" 30 0 > /dev/null     # takes the only slot
sleep 0.5
$C submit "echo old-low" 10 0 > /dev/null
sleep 13
$C submit "echo new-mid" 10 2 > /dev/null
sleep 6

stop_all
grep -E "accepted|sched|sent to worker" /tmp/trace_server.log
