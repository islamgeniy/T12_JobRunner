#!/bin/bash
#
# run_all.sh - runs rows 1 to 13 unattended
# Owner: Bulat (Testing and load).
#
# Rows 2-6, 12 and 13 are written in this file.
# Rows 1, 7, 8, 9, 10 and 11 are in the other scripts of tests/,
# which this script calls at the end.
#
# Run from the repository root:  bash tests/run_all.sh

source tests/lib.sh

# Returns 0 if process $1 is alive. A zombie (state Z) counts as gone.
is_running() {
    S=$(ps -o stat= -p $1 2>/dev/null)
    [ -n "$S" ] && [ "${S:0:1}" != "Z" ]
}

# Waits up to 2 s for process $1 to exit. Returns 0 if it did.
wait_exit() {
    for i in 1 2 3 4; do
        is_running $1 || return 0
        sleep 0.5
    done
    return 1
}

# First line of "status <id>"
st() {
    $C status $1 | head -n1
}

make > /tmp/make.log 2>&1 || { echo "make failed, see /tmp/make.log"; exit 1; }

#Rows 2 to 6: one server and one worker with K = 1 
start_server
start_worker 1

# Row 2: echo hello
ID=$($C submit "echo hello" 10 | head -n1)
sleep 2
check "row 2: status" "$ID DONE 0" "$(st $ID)"
check "row 2: fetch" "hello" "$($C fetch $ID)"

# Row 3: exit code and error output
JA=$($C submit "exit 3" 10 | head -n1)
JB=$($C submit "ls /nonexistent" 10 | head -n1)
sleep 3
check "row 3: exit 3" "$JA DONE 3" "$(st $JA)"
check "row 3: ls fails" "$JB DONE 2" "$(st $JB)"
NOFILE=$($C fetch $JB | grep -c "No such file")
check "row 3: output has 'No such file'" 1 "$NOFILE"

# Row 4: timeout kills the whole job
ID=$($C submit "sleep 100" 2 | head -n1)
sleep 4
check "row 4: status" "$ID KILLED TIMEOUT" "$(st $ID)"
check "row 4: no 'sleep 100' left" 0 "$(pgrep -xfc 'sleep 100')"

# Row 5: cancel a running job
ID=$($C submit "sleep 30" 60 | head -n1)
sleep 1
check "row 5: job is running" "$ID RUNNING" "$(st $ID)"
check "row 5: cancel" "$ID CANCELLED" "$($C cancel $ID | head -n1)"
sleep 1
check "row 5: status after cancel" "$ID CANCELLED" "$(st $ID)"
check "row 5: no 'sleep 30' left" 0 "$(pgrep -xfc 'sleep 30')"

# Row 6: K = 1, three jobs must run one at a time
J1=$($C submit "sleep 3" 20 | head -n1)
J2=$($C submit "sleep 3" 20 | head -n1)
J3=$($C submit "sleep 3" 20 | head -n1)
MAX=0
DONE=0
SECONDS=0                       # bash counter of seconds
while [ "$SECONDS" -lt 12 ]; do
    N=$(pgrep -xfc "sleep 3")
    [ "$N" -gt "$MAX" ] && MAX=$N
    DONE=0
    for J in $J1 $J2 $J3; do
        [ "$(st $J)" = "$J DONE 0" ] && DONE=$((DONE + 1))
    done
    [ "$DONE" -eq 3 ] && break
    sleep 0.5
done
[ "$MAX" -le 1 ] && ONE=yes || ONE=no
check "row 6: never more than 1 job at a time (max $MAX)" yes "$ONE"
check "row 6: all 3 jobs DONE 0 within 12 s" 3 "$DONE"

stop_all
sleep 1

# Row 12: SIGTERM on worker and on server 

start_server
start_worker 1

ID=$($C submit "sleep 30" 60 | head -n1)
sleep 1
kill -TERM $WORKER_PID
sleep 2
check "row 12: status after worker SIGTERM" "$ID KILLED SIGNAL 9" "$(st $ID)"
check "row 12: no 'sleep 30' left" 0 "$(pgrep -xfc 'sleep 30')"
is_running $WORKER_PID && ALIVE=yes || ALIVE=no
check "row 12: worker has exited" no "$ALIVE"

kill -TERM $SERVER_PID
wait_exit $SERVER_PID && EXITED=yes || EXITED=no
check "row 12: server exits within 2 s" yes "$EXITED"

./server $PORT > /tmp/server2.log 2>&1 &    # a new server at once
SERVER_PID=$!
sleep 1
is_running $SERVER_PID && ALIVE=yes || ALIVE=no
check "row 12: new server starts on the same port" yes "$ALIVE"
check "row 12: no 'Address already in use'" 0 "$(grep -c 'Address already in use' /tmp/server2.log)"

stop_all
sleep 1

# Row 13: kill -9 on the server, nothing is lost 

start_server                    # this also deletes jobs.log
start_worker 1

JA=$($C submit "echo a" 10 | head -n1)
sleep 2
JB=$($C submit "sleep 4" 20 | head -n1)
JC=$($C submit "echo c" 10 | head -n1)
sleep 1

kill -9 $SERVER_PID
kill -TERM $WORKER_PID
wait $SERVER_PID $WORKER_PID 2>/dev/null    # both have exited

# Start again WITHOUT deleting jobs.log (start_server would delete it)
./server $PORT > /tmp/server.log 2>&1 &
SERVER_PID=$!
sleep 1
start_worker 1
sleep 12

check "row 13: A status" "$JA DONE 0" "$(st $JA)"
check "row 13: B status (ran again)" "$JB DONE 0" "$(st $JB)"
check "row 13: C status" "$JC DONE 0" "$(st $JC)"
check "row 13: fetch A" "a" "$($C fetch $JA)"
check "row 13: fetch C" "c" "$($C fetch $JC)"

JD=$($C submit "echo d" 10 | head -n1)
[ "$JD" != "$JA" ] && [ "$JD" != "$JB" ] && [ "$JD" != "$JC" ] && NEW=yes || NEW=no
check "row 13: new id differs from A, B and C ($JD)" yes "$NEW"

stop_all
sleep 1

# The other scripts: rows 1, 7, 8, 9, 10, 11 
for T in basic eight_clients zombies fd_leak; do
    echo "--- tests/$T.sh ---"
    bash tests/$T.sh
    check "tests/$T.sh passes" 0 "$?"
    sleep 1
done

echo "=== TOTAL ==="
summary
