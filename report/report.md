# SOC 3010 Operating Systems — Term Project Report

**Team 12** · Team leader: Islam · Repository: `https://github.com/islamgeniy/T12_JobRunner`\
Code described by this report: commit `TODO(Jamoliddin): hash of the last CODE commit before report.pdf is added` (the report cannot name the commit that contains it)

<!--
  DRAFT v0.2 (Jamoliddin, 2 Dec 2026; updated by Islam, 3 Dec 2026: the server moved to Islam
  and uses threads, function names follow docs/server.md, owners table follows OWNERS.md).
  Rules from Details 2 §5: one PDF named report.pdf in the repo root, AT MOST 4 PAGES,
  exactly these six headings in this order, written from what we BUILT, not what we hoped.
  Every "> TODO" block below must be gone before export. Check the page count after export.
-->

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

**Trace.** Real run on TODO-date, worker with K = 1, server log `server.log`, unedited lines:

```
TODO(Amir): paste the real server output. The trace must show, in order:
  1. a long job occupies the only slot (e.g. submit "sleep 5" 10 0);
  2. several priority-0 jobs are submitted, then one priority-9 job;
  3. the priority-9 job is dispatched BEFORE the older priority-0 jobs (priority works);
  4. a priority-0 job that waited long enough is dispatched before a newer high one (aging works).
Keep the command that produced it: put it in tests/ (e.g. tests/trace_policy.sh) so we can
answer "where did the trace in your report come from?" at the fair.
```

> TODO(Jamoliddin): one sentence under the trace pointing at the lines that prove points 3 and 4.

## 4. Part 2: the journal

**Line format** (`jobs.log`, written with `journal_append` from the given `journal.h`):

```
SUBMIT <id> <timeout> <priority> <command>   SUBMIT T12-7 10 0 sort big.txt
STATE  <id> <state>                          STATE T12-7 RUNNING
                                             STATE T12-7 DONE 0
```

**Write first, then answer.** Every change goes through one function, `jobs_set_state()` (a new job through `jobs_submit()`): `journal_append` (which calls `fsync`) → change the table → answer the client / send `RUN`. Both run with `table_lock` held, so the order of the lines in the file is the order of the changes (Details 2 §3). If `journal_append` fails, the change is not made; for a `SUBMIT` the client gets `ERR journal`. A finished job's output is written to `out/<id>` **before** its final `STATE` line.

**What the server does at restart, in order:**

1. `journal_read_open("jobs.log")` — no file means an empty table.
2. For every line, `apply()` it (inside `jobs_init()`): it only changes the table and never writes to the journal; an unknown line is skipped.
3. `journal_read_close`.
4. Every job still `RUNNING` goes back to `QUEUED` (it will run again from the start).
5. The next id = the highest number seen + 1, so no id is issued twice.
6. `journal_open("jobs.log")` for appending, and only then `server_listen` on the port.

**A command that must not run twice:** `echo x >> counter.txt`. If the server dies while it is `RUNNING`, it is re-queued and runs again, so `counter.txt` gets the line twice. Anything that appends, sends or charges has the same problem; `echo hello` or `sort big.txt` do not.

> TODO(Abdulloh): confirm the format and the restart order match `jobs.c` exactly; give the line number of the `journal_append` that runs before the answer (the examiner asks for it). Add one real `jobs.log` excerpt from row 13.

## 5. One real failure

> TODO(Islam): confirm what you saw on Ubuntu 24.04 (GCC 13) and paste your output.

**What went wrong.** Compiled in strict C99 mode (`-std=c99`), the server does not build: the given `journal.h` calls `ftruncate()` (to cut off a half-written last line of `jobs.log`), and strict C99 hides that POSIX function. GCC 13 on Ubuntu 24.04 only warns about an implicit declaration; GCC 14 and later stop with an error.

```
$ gcc --version | head -1
gcc (GCC) 16.2.1 20260810
$ gcc -Wall -std=c99 -I src -c /tmp/t.c -o /tmp/t.o
In file included from /tmp/t.c:1:
src/journal.h: In function 'journal_open':
src/journal.h:41:9: error: implicit declaration of function 'ftruncate'; did you mean 'strncat'? [-Wimplicit-function-declaration]
   41 |     if (ftruncate(fd, end) == -1) {
      |         ^~~~~~~~~
```

**How we found the cause.** The message names `ftruncate` at `journal.h:41`. `man 2 ftruncate` lists it under POSIX feature-test macros, not ISO C; `-std=c99` turns off the GNU defaults (`_DEFAULT_SOURCE`) that make `<unistd.h>` declare it. Built without `-std=c99`, the same file compiles with no warnings. Details 2 §3 says the same: "do not add -std=c99 to your flags".

**What we changed.** The `Makefile` uses the compiler's default mode and says why in a comment; the README warns everyone not to add the flag. `journal.h` stays unchanged, as required. Check: `make` on a fresh clone builds with no warnings (TODO: confirm on the Ubuntu VM).

<!--
  Backup candidate (docs/protocol.md §6): net.h's read_line() treated a half
  line from a client that died mid-SUBMIT ("SUBMIT 10 0 sle") as a whole message, and
  client_connect() exited with 1 instead of the required 3. Fixed by recv_line()/tcp_connect()
  in protocol.c. Usable ONLY if Islam still has the real test output that showed it.
-->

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
