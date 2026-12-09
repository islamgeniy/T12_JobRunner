#!/bin/bash
#
# eight_clients.sh - rows 7 and 8 
# Owner: Bulat (Testing and load)
# Row 7: eight clients submit at the same moment
# Row 8: a silent client must not block another one
# Run from the repository root, after make:  bash tests/eight_clients.sh

source tests/lib.sh

TMP=$(mktemp -d)                # folder for the ids of the eight clients

start_server
start_worker                    # K = 1, as in row 1

# Row 7: eight clients at once 

# Start all eight submits in the background and remember their pids
# We wait only for these pids: a bare "wait" would also wait for the
# server and the worker, which never exit
T0=$(date +%s%N)                # time in nanoseconds
SECONDS=0                       # bash counter of seconds, used below
PIDS=""
for i in 1 2 3 4 5 6 7 8; do
    $C submit "sleep 2" 10 > $TMP/id$i &
    PIDS="$PIDS $!"
done
wait $PIDS
MS=$(( ($(date +%s%N) - T0) / 1000000 ))

# Eight different ids: sort -u drops repeats, wc -l counts what is left
UNIQUE=$(cat $TMP/id* | sort -u | wc -l)
check "row 7: 8 different ids" 8 "$UNIQUE"

[ "$MS" -le 2000 ] && FAST=yes || FAST=no
check "row 7: ids received within 2 s (took $MS ms)" yes "$FAST"

# Ask every job for its status until all are "DONE 0" or 25 s have passed
DONE=0
while [ "$SECONDS" -lt 25 ]; do
    DONE=0
    for f in $TMP/id*; do
        ID=$(head -n1 $f)
        [ "$($C status $ID | head -n1)" = "$ID DONE 0" ] && DONE=$((DONE + 1))
    done
    [ "$DONE" -eq 8 ] && break
    sleep 1
done
check "row 7: all 8 jobs DONE 0 within 25 s" 8 "$DONE"

#Row 8: a silent client 

# nc connects and says nothing. "sleep 15 |" keeps its input open,
# otherwise nc would see the end of input and disconnect at once
sleep 15 | nc $HOST $PORT &
NC_PID=$!
sleep 1

# While nc is silent, a normal client must still get its id within 2 s
ID=$(timeout 2 $C submit "echo x" 10 | head -n1)
[ -n "$ID" ] && GOT=yes || GOT=no
check "row 8: submit works while another client is silent" yes "$GOT"

kill $NC_PID 2>/dev/null

#Cleanup 
rm -rf $TMP
stop_all
summary
