#!/bin/bash
#
# zombies.sh - row 10 of Details 1 §5.4.
# Owner: Bulat (Testing and load).
#
# A zombie is a finished child process that nobody has waited for.
# We run jobs that end in different ways, then look for state Z.
#
# Run from the repository root, after make:  bash tests/zombies.sh

source tests/lib.sh

start_server
start_worker 4                  # K = 4, so the jobs run in parallel

# Jobs that end in different ways: normal exit, exit code,
# killed by timeout, cancelled by the client.
$C submit "echo hello" 10 > /dev/null
$C submit "exit 3" 10 > /dev/null
$C submit "sleep 100" 2 > /dev/null
ID=$($C submit "sleep 30" 60 | head -n1)
sleep 1
$C cancel $ID > /dev/null
sleep 5                         # let the timeout fire and everything end

# ps lists the children of the worker (--ppid); we count those in state Z.
ZOMBIES=$(ps -o stat= --ppid $WORKER_PID | grep -c '^Z')
check "row 10: no zombie children of the worker" 0 "$ZOMBIES"

# The server should have none either.
ZOMBIES=$(ps -o stat= --ppid $SERVER_PID | grep -c '^Z')
check "row 10: no zombie children of the server" 0 "$ZOMBIES"

stop_all
summary
