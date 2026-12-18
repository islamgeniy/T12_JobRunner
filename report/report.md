# SOC 3010 Operating Systems — Term Project Report

**Team 12** · Team leader: Islam · Repository: `https://github.com/islamgeniy/T12_JobRunner`\
Code described by this report: commit `21fcadd` (the last code commit before report.pdf is added; the report cannot name the commit that contains it)

## 1. Design in one diagram

```
  Machine A: ./server 5000                     Machine B: ./worker <A's IP> 5000 K
 +--------------------------------------+     +----------------------------------+
 | main: replay jobs.log, then accept() |     |                                  |
 | one thread per connection:           |<----| HELLO K   (worker connects once) |
 |   client: one request, one reply     |     |                                  |
 |   worker: reads REPORT / BYE         |<----| REPORT id n state + n bytes      |
 | dispatcher thread:                   |---->| RUN id timeout cmd               |
 |   sched_next() picks WHICH job,      |     |   fork, setpgid, stdout -> pipe, |
 |   free worker slot decides WHEN      |     |   exec /bin/sh -c cmd            |
 | job table + workers[] under          |---->| CANCEL id                        |
 |   one mutex (table_lock)             |     |   kill(-pgid, SIGKILL)           |
 |   | journal line FIRST               |     +----------------------------------+
 |   v                                  |
 | jobs.log           out/<id>          |
 +--------------------------------------+
        ^
        | TCP: one request, one reply, close
  ./client <host> 5000 submit | status | cancel | fetch   (either machine)
```

- **Programs and machines.** `server` runs on machine A; one or more `worker`s run on machine B (at the fair: two VMs with bridged networking, or two laptops). `client` can run on either machine.
- **Connections.** Client → server: a short TCP connection per command. Worker → server: one long TCP connection, opened by the worker, so the server needs no list of workers.
- **Threads.** The server uses one thread per connection plus one dispatcher thread. One mutex (`table_lock`) protects the job table, the worker slots and every write to a worker socket; a condition variable wakes the dispatcher when a job or a slot appears. A client that says nothing is closed after 30 s and never blocks the others. Details: `docs/server.md`.
- **State.** The job table lives **only in the server**. The journal `jobs.log` and the job outputs `out/<id>` live in the directory the server was started from. The worker keeps nothing after it reports.

## 2. The protocol

Every message is one line ending in `\n`, words separated by one space, read in a loop until `\n` (`recv_line` in `src/protocol.c`). The command is always the **last field** and takes the rest of the line. Full details: `docs/protocol.md`.

| Message | Fields | Sender → receiver | Answer |
|---|---|---|---|
| `SUBMIT` | `<timeout> <priority> <command>` | client → server | `OK T12-n` · `ERR bad timeout` · `ERR bad priority` · `ERR command too long` · `ERR journal` |
| `STATUS` | `<id>` | client → server | `OK <id> <state>` · `UNKNOWN <id> UNKNOWN` |
| `CANCEL` | `<id>` | client → server | `OK <id> CANCELLED` · `NO <id> ALREADY FINISHED` · `UNKNOWN <id> UNKNOWN` |
| `FETCH` | `<id>` | client → server | `OK <nbytes>` + exactly `nbytes` bytes · `NO <id> NOT FINISHED` · `UNKNOWN <id> UNKNOWN` |
| `HELLO` | `<K>` | worker → server (first message) | none |
| `RUN` | `<id> <timeout> <command>` | server → worker | none (the job is `RUNNING` when sent) |
| `CANCEL` | `<id>` | server → worker | the worker kills the job's process group, then sends `REPORT … CANCELLED` |
| `REPORT` | `<id> <nbytes> <state>` + `nbytes` bytes of output | worker → server | none |
| `BYE` | — | worker → server (on SIGTERM, after all `REPORT`s) | none |

Anything the server does not understand gets `ERR bad request`. For a `RUNNING` job the server sends `CANCEL` to its worker and answers the client only after the worker's `REPORT` (at most 5 s), so the job is really dead when the client prints `CANCELLED`.

**Replies to the client.** The first word decides the client's exit code and stream; the rest of the line is printed as it is: `OK` → stdout, 0 · `NO` → stdout (stderr for `FETCH`), 1 · `UNKNOWN` → stdout, 2 · `ERR` → stderr, 4. Connection refused → `client: cannot connect to <host>:<port>` on stderr, exit 3.

**How the answer to `fetch` ends.** With a length prefix: the header line `OK <nbytes>` is followed by exactly `nbytes` raw bytes and nothing else, so output with many lines or no final `\n` arrives byte for byte. `recv_line` reads the header one byte at a time, so it never swallows output bytes; `recv_bytes` then reads exactly `nbytes`. `REPORT` uses the same framing.

## 3. The policy and a trace that proves it

**Policy: priority with aging.** `sched_next()` in `src/scheduler.c` picks the `QUEUED` job with the highest *effective priority* = `prio + wait_seconds / 5` (`SCHED_AGING_STEP_SEC = 5` in `scheduler.h`); ties go to the smallest job number, i.e. the oldest job (FIFO). A priority-0 job gains +1 for every 5 s it waits, so after 45 s it reaches 9 and, being older, beats every newer priority-9 job: nothing starves. Pure FIFO is kept for comparison: `make clean && make POLICY=fifo`.

**Trace.** Real run on 18 Dec 2026 (Ubuntu 24.04 VM, gcc 13.3.0), one worker with K = 1, produced by `bash tests/trace_policy.sh`. Server log lines are unedited; the script keeps only the `accepted`, `sched` and `sent to worker` lines:

```
server: sched[AGING]: pick T12-1 (prio=0, wait=0s, eff=0, queued=1)
server: job T12-1 accepted: sleep 4
server: job T12-1 sent to worker 1 (busy 1/1)
server: job T12-2 accepted: echo low-1
server: job T12-3 accepted: echo low-2
server: job T12-4 accepted: echo low-3
server: job T12-5 accepted: echo high
server: sched[AGING]: pick T12-5 (prio=9, wait=4s, eff=9, queued=4)
server: job T12-5 sent to worker 1 (busy 1/1)
server: sched[AGING]: pick T12-2 (prio=0, wait=4s, eff=0, queued=3)
server: job T12-2 sent to worker 1 (busy 1/1)
server: sched[AGING]: pick T12-3 (prio=0, wait=4s, eff=0, queued=2)
server: job T12-3 sent to worker 1 (busy 1/1)
server: sched[AGING]: pick T12-4 (prio=0, wait=4s, eff=0, queued=1)
server: job T12-4 sent to worker 1 (busy 1/1)
server: job T12-6 accepted: sleep 16
server: sched[AGING]: pick T12-6 (prio=0, wait=0s, eff=0, queued=1)
server: job T12-6 sent to worker 1 (busy 1/1)
server: job T12-7 accepted: echo old-low
server: job T12-8 accepted: echo new-mid
server: sched[AGING]: pick T12-7 (prio=0, wait=16s, eff=3, queued=2)
server: job T12-7 sent to worker 1 (busy 1/1)
server: sched[AGING]: pick T12-8 (prio=2, wait=3s, eff=2, queued=1)
server: job T12-8 sent to worker 1 (busy 1/1)
```

T12-5 (priority 9, submitted last) is picked before the older priority-0 jobs T12-2..4: priority works. T12-7 (priority 0, waited 16 s, eff = 3) is picked before the newer T12-8 (priority 2, eff = 2): aging works; without aging T12-8 would run first. (The first `pick T12-1` line comes before `T12-1 accepted` only because the dispatcher prints before the client thread does.)

## 4. Part 2: the journal

**Line format** (`jobs.log`, written with `journal_append` from the given `journal.h`):

```
SUBMIT <id> <timeout> <priority> <command>   SUBMIT T12-7 10 0 sort big.txt
STATE  <id> <state>                          STATE T12-7 RUNNING
                                             STATE T12-7 DONE 0
```

**Write first, then answer.** Every change goes through one function, `jobs_set_state()` (a new job through `jobs_submit()`): `journal_append` (which calls `fsync`) → change the table → answer the client / send `RUN`. Both run with `table_lock` held, so the order of the lines in the file is the order of the changes (Details 2 §3). If `journal_append` fails, the change is not made; for a `SUBMIT` the client gets `ERR journal`. A finished job's output is written to `out/<id>` **before** its final `STATE` line.

**What the server does at restart, in order:**

All of this is `jobs_init()` in `src/jobs.c`, called from `main` in `src/server.c` before the port is opened.

1. Create `out/` if it does not exist.
2. `journal_read_open("jobs.log")` (no file means an empty table); `apply()` every line (it only changes the table, never writes; an unknown line is skipped); `journal_read_close`.
3. `journal_open("jobs.log")` for appending.
4. Every job still `RUNNING` goes back to `QUEUED` through `jobs_set_state()`, so this change is journalled too (`STATE T12-2 QUEUED` below).
5. The next id is already the highest number seen + 1: no id is issued twice.
6. Only then `server_listen()` on the port.

**A command that must not run twice:** `echo x >> counter.txt`. If the server dies while it is `RUNNING`, it is re-queued and runs again, so `counter.txt` gets the line twice. Anything that appends, sends or charges has the same problem; `echo hello` or `sort big.txt` do not.

**The line written before the answer:** `src/jobs.c:389` (`SUBMIT`, in `jobs_submit()`) and `src/jobs.c:408` (`STATE`, in `jobs_set_state()`).

**Row 13, real run** (18 Dec 2026, Ubuntu 24.04 VM). `kill -9` on the server while T12-1 was `DONE 0`, T12-2 (`sleep 4`) `RUNNING` and T12-3 `QUEUED`; worker stopped with `kill -TERM`, both started again. After the restart all three answer `DONE 0`, `fetch T12-1` still prints `a`, and the next id is T12-4. The whole `jobs.log`:

```
SUBMIT T12-1 10 0 echo a
STATE T12-1 RUNNING
STATE T12-1 DONE 0
SUBMIT T12-2 20 0 sleep 4
STATE T12-2 RUNNING
SUBMIT T12-3 10 0 echo c
STATE T12-2 QUEUED
STATE T12-2 RUNNING
STATE T12-2 DONE 0
STATE T12-3 RUNNING
STATE T12-3 DONE 0
SUBMIT T12-4 10 0 echo d
STATE T12-4 RUNNING
STATE T12-4 DONE 0
```

Line 7, `STATE T12-2 QUEUED`, is the one written at restart: T12-2 then ran again from the start.

## 5. One real failure

**What went wrong.** Compiled in strict C99 mode (`-std=c99`), the server does not build. Strict C99 hides every POSIX name that is not in ISO C: `getaddrinfo` and `struct addrinfo` (used by `net.h` and `protocol.c`), `O_CLOEXEC` (used by `jobs.c`) and `ftruncate`, which the given `journal.h` calls to cut off a half-written last line of `jobs.log`. Real output on our Ubuntu 24.04 VM, 18 Dec 2026:

```
$ gcc --version | head -1
gcc (Ubuntu 13.3.0-6ubuntu2~24.04.1) 13.3.0
$ make CFLAGS="-Wall -Wextra -g -pthread -std=c99" server
src/net.h:50:21: error: storage size of ‘hints’ isn’t known
src/net.h:58:24: error: invalid use of undefined type ‘struct addrinfo’
...                                                        (make exits with 2)
$ gcc -Wall -std=c99 -I src -c /tmp/t.c -o /tmp/t.o        # t.c only includes journal.h
In file included from /tmp/t.c:1:
src/journal.h: In function ‘journal_open’:
src/journal.h:41:9: warning: implicit declaration of function ‘ftruncate’; did you mean ‘strncat’? [-Wimplicit-function-declaration]
```

The `journal.h` problem is the dangerous one: GCC 13 only warns about it, so it is easy to miss, and GCC 14 and later stop with an error, because they turned implicit function declarations into errors.

**How we found the cause.** Each message names a POSIX function, type or flag (`getaddrinfo`, `struct addrinfo`, `O_CLOEXEC`, `ftruncate` at `journal.h:41`). `man 2 ftruncate` lists it under POSIX feature-test macros, not ISO C; `-std=c99` turns off the GNU defaults (`_DEFAULT_SOURCE`) that make the system headers declare these names. Built without `-std=c99`, the same files compile with no warnings. Details 2 §3 says the same: "do not add -std=c99 to your flags".

**What we changed.** The `Makefile` uses the compiler's default mode and says why in a comment; the README warns everyone not to add the flag. `journal.h` stays unchanged, as required. Checked on the Ubuntu 24.04 VM (gcc 13.3.0) on 18 Dec 2026: `make` builds `server`, `worker` and `client` with no warnings, and `bash tests/run_all.sh` passes rows 1–13 (`PASS=29 FAIL=0`).

## 6. Who owns what

| # | Component | Owner | Files |
|---|---|---|---|
| 1 | Protocol, client and server | Islam (team leader) | `src/protocol.h`, `src/protocol.c`, `src/client.c`, `src/server.h`, `src/server.c`, `docs/protocol.md`, `docs/server.md` |
| 2 | Scheduler and policy | Amir | `src/scheduler.h`, `src/scheduler.c` |
| 3 | Worker and limits | Mirakbar | `src/worker.c` |
| 4 | Durability and recovery | Abdulloh | `src/jobs.h`, `src/jobs.c` |
| 5 | Operations and report | Jamoliddin | `Makefile`, `README.md`, `.gitignore`, `report.pdf` |
| 6 | Testing and load | Bulat | `tests/*.sh` |

This table agrees with `README.md` and `OWNERS.md`. `src/net.h` and `src/journal.h` are the course files, unchanged.
