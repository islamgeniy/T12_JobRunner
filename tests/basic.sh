#!/bin/bash
#
# basic.sh - checks that need only the server and the client (no worker).
# Owner: Bulat (Testing and load).
#
# Covers: row 1 (make and the server start line), row 9 (unknown id),
# the client exit code 3, status QUEUED, and the server part of row 12
# (clean exit on SIGTERM, new server on the same port at once).
#
# Run from the repository root:  bash tests/basic.sh

source tests/lib.sh

# Returns 0 if process $1 is alive. A zombie (state Z) counts as gone.
is_running() {
    S=$(ps -o stat= -p $1 2>/dev/null)
    [ -n "$S" ] && [ "${S:0:1}" != "Z" ]
}

# Row 1: make 

make > /tmp/make.log 2>&1
MAKE_CODE=$?
check "row 1: make succeeds" 0 "$MAKE_CODE"

[ -x ./server ] && [ -x ./worker ] && [ -x ./client ] && BUILT=yes || BUILT=no
check "row 1: server, worker and client exist" yes "$BUILT"

# Client exit code 3: server not running 

# Port 5999 has no server. The message goes to stderr, so we send
# stderr into the variable (2>&1) and throw stdout away (>/dev/null).
ERR=$(./client $HOST 5999 status T12-1 2>&1 >/dev/null)
CODE=$?
check "no server: exit code 3" 3 "$CODE"
check "no server: message on stderr" "client: cannot connect to $HOST:5999" "$ERR"

# Row 1: the server start line 

start_server

LINES=$(grep -c "server: listening on port $PORT" /tmp/server.log)
check "row 1: server prints its start line" 1 "$LINES"

# Row 9: unknown id

OUT=$($C status T12-99999)
CODE=$?
check "row 9: status of unknown id" "T12-99999 UNKNOWN" "$(echo "$OUT" | head -n1)"
check "row 9: exit code 2" 2 "$CODE"

# A job with no worker stays QUEUED 

ID=$($C submit "echo hello" 10 | head -n1)
[[ "$ID" == T12-* ]] && PREFIX=yes || PREFIX=no
check "submit: id starts with T12-" yes "$PREFIX"

OUT=$($C status $ID)
check "status: job waits in the queue" "$ID QUEUED" "$(echo "$OUT" | head -n1)"

# Row 12, server part: SIGTERM

kill -TERM $SERVER_PID
for i in 1 2 3 4; do            # up to 2 s, checking every 0.5 s
    is_running $SERVER_PID || break
    sleep 0.5
done
is_running $SERVER_PID && ALIVE=yes || ALIVE=no
check "row 12: server exits within 2 s after SIGTERM" no "$ALIVE"

# A new server on the same port must start at once.
./server $PORT > /tmp/server2.log 2>&1 &
SERVER_PID=$!
sleep 1
is_running $SERVER_PID && ALIVE=yes || ALIVE=no
check "row 12: new server starts on the same port" yes "$ALIVE"

BUSY=$(grep -c "Address already in use" /tmp/server2.log)
check "row 12: no 'Address already in use'" 0 "$BUSY"

# Cleanup 
stop_all
summary
