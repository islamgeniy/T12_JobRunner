#!/bin/bash
#
# Owner: Bulat (Testing and load).
#
# A file descriptor (fd) is an open file or socket of a process.
# If a program forgets to close one, the number grows with every job.
# We count open fds of the server and the worker before and after
# 100 jobshe number must be the same
#
# Run from the repository root, after make:  bash tests/fd_leak.sh

source tests/lib.sh

# Counts the open fds of process $1 (every entry in /proc/<pid>/fd is one)
count_fds() {
    ls /proc/$1/fd | wc -l
}

start_server
start_worker 4

SERVER_BEFORE=$(count_fds $SERVER_PID)
WORKER_BEFORE=$(count_fds $WORKER_PID)

# Submit 100 short jobs one after another
for i in $(seq 1 100); do
    LAST=$($C submit "echo hi" 10 | head -n1)
done

# Wait until the last job is done (at most 30 s), then a bit more
# so that every connection and pipe is closed before we count again.
for i in $(seq 1 30); do
    [ "$($C status $LAST | head -n1)" = "$LAST DONE 0" ] && break
    sleep 1
done
sleep 2

SERVER_AFTER=$(count_fds $SERVER_PID)
WORKER_AFTER=$(count_fds $WORKER_PID)

check "row 11: server fds same before and after" "$SERVER_BEFORE" "$SERVER_AFTER"
check "row 11: worker fds same before and after" "$WORKER_BEFORE" "$WORKER_AFTER"

stop_all
summary
