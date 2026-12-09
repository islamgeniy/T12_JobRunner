#!/bin/bash
#
# lib.sh - helpers shared by all test scripts.
# Owner: Bulat (Testing and load). Contract: Details 1 §5.4.
#
# Every test script starts with:   source tests/lib.sh
# and then uses start_server, start_worker, check and summary.

HOST=127.0.0.1
PORT=5000
C="./client $HOST $PORT"        # $C in Details 1 means exactly this

PASS=0                          # checks that passed
FAIL=0                          # checks that failed

# check "name" "expected" "actual"
# Compares two values, prints PASS or FAIL and counts the result,
# so a test script can run many checks and report once at the end.
check() {
    if [ "$2" = "$3" ]; then
        echo "PASS: $1"
        PASS=$((PASS + 1))
    else
        echo "FAIL: $1 (expected '$2', got '$3')"
        FAIL=$((FAIL + 1))
    fi
}

# Removes the old journal and outputs, so each test starts from an
# empty job table, then runs the server in the background.
# Its pid stays in SERVER_PID for stop_all and for kill -9 tests.
start_server() {
    rm -rf jobs.log out
    ./server $PORT > /tmp/server.log 2>&1 &
    SERVER_PID=$!
    sleep 1                     # give it time to start listening
}

# Runs one worker in the background. The optional argument is K,
# the number of jobs at once (default 1). Pid stays in WORKER_PID.
start_worker() {
    ./worker $HOST $PORT ${1:-1} > /tmp/worker.log 2>&1 &
    WORKER_PID=$!
    sleep 1                     # give it time to connect
}

# Stops worker and server with SIGTERM, the clean way of Details 1 §4.4,
# and waits until both have exited. Errors are ignored: a process
# may already be gone.
stop_all() {
    kill -TERM $WORKER_PID $SERVER_PID 2>/dev/null
    wait 2>/dev/null
}

# Prints the totals. Returns 0 only if no check failed, so the caller
# (or run_all.sh) can use the exit code of the whole script.
summary() {
    echo "PASS=$PASS FAIL=$FAIL"
    [ "$FAIL" -eq 0 ]
}
