# Server design — v0.2

Owner: **Islam** · files `src/server.h`, `src/server.c` · wire format: `docs/protocol.md`

The server is split into three parts with three owners:

| Part | Owner | Files | Decides |
|------|-------|-------|---------|
| Server | Islam | `src/server.h`, `src/server.c` | threads, sockets, locking, **when** a job is dispatched, worker slots, cancel waiting |
| Job table + journal | Abdulloh | `src/jobs.h`, `src/jobs.c` | job records, `jobs_set_state`, `jobs.log`, replay at restart, `out/<id>` |
| Policy | Amir | `src/scheduler.h`, `src/scheduler.c` | **which** QUEUED job runs next, and the trace that proves it |

`server.c` compiles only together with `jobs.c` and `scheduler.c`. Section 3 is the exact list of functions it calls; the two headers must declare them with these names and types.

---

## 1. Threads and locking

| Thread | Does |
|--------|------|
| `main` | `jobs_init("jobs.log")` (replay **before** listening), `server_listen(port)` from `net.h`, then an `accept()` loop; one detached thread per connection |
| `connection_thread` | reads the first line. `HELLO <K>` → worker session (lasts until the worker leaves). Anything else → one client request, one reply, `close`. A connection silent for `CLIENT_IDLE_SEC` (30 s) is closed |
| `dispatcher_thread` | sleeps on a condition variable until a job is `QUEUED` **and** some worker has a free slot; then `jobs_set_state(RUNNING)` (journal first) and sends `RUN` |

**One mutex, `table_lock`**, protects the job table, the `workers[]` array and every write to a worker socket. Because `RUN` and `CANCEL` are both sent with `table_lock` held, two threads never mix their lines on one worker socket. This is the rule of `protocol.md` §3.1; no separate write mutex per socket is needed.

**One condition variable, `table_changed`**, is broadcast after every change somebody may be waiting for: a new job, a new worker, a `REPORT`, a worker leaving. Waits are always in a `while` loop and always timed (the dispatcher every 1 s, so aging can progress; a cancel for at most 5 s).

**Rules**

1. `jobs_*` and `sched_next` are always called with `table_lock` held, so `jobs.c` and `scheduler.c` need **no locks of their own**. Details 2 §3 ("hold the mutex while you write the journal line and apply it") is satisfied by this.
2. Never send to a **client** with `table_lock` held; copy what you need, unlock, then reply.
3. A `job_t *` is valid only while `table_lock` is held. After `pthread_cond_timedwait` the job is looked up again by its number (the table may have grown and moved).
4. Disk work for output (`jobs_save_output`, `jobs_load_output`) is done **without** the lock.

## 2. What happens, message by message

| Event | Server does (in this order) |
|-------|-----------------------------|
| `SUBMIT t p cmd` | check fields → lock → `jobs_submit` (journals `SUBMIT`) → broadcast → unlock → reply `OK T12-n` |
| `STATUS id` | lock → `jobs_find` → `jobs_state_text` → unlock → reply |
| `CANCEL id`, job `QUEUED` | lock → `jobs_set_state(CANCELLED)` → unlock → reply `OK … CANCELLED` |
| `CANCEL id`, job `RUNNING` | lock → `cancel_requested = 1` → send `CANCEL id` to its worker → wait up to 5 s for a final state → if still not final: `jobs_set_state(CANCELLED)` → unlock → reply |
| `FETCH id` | lock → is it final? → unlock → `jobs_load_output` → reply `OK <n>` + n bytes |
| `HELLO K` | `K` must be 1..`MAX_K` (64), else close → take a free `workers[]` slot (none of `MAX_WORKERS` free: close) → `busy = 0` → broadcast |
| dispatcher wakes | `least_busy_free_worker()` (least busy with `busy < k`) → `sched_next(now)` → `jobs_set_state(RUNNING)` → `job.worker = slot`, `busy++` → send `RUN` |
| `REPORT id n state` + n bytes | read the bytes → not a job of this worker: ignore → `jobs_save_output` (file first) → lock → `busy--` → `jobs_set_state(final)` if still `RUNNING` (a job whose cancel timed out keeps `CANCELLED`) → broadcast |
| worker EOF / `BYE` / bad message | lock → its `RUNNING` jobs: `CANCELLED` if a cancel was pending, else back to `QUEUED` → close the socket, free the slot → broadcast |
| `SIGTERM` / `SIGINT` | handler writes `server: shutting down` and calls `_exit(0)` (async-signal-safe, Slide 3); every journal line is already on disk |

## 3. Contract: what `server.c` needs from the other two files

### 3.1 `src/jobs.h` (Abdulloh)

```c
#include <stddef.h>
#include <time.h>
#include "protocol.h"           /* MAX_CMD, JOB_ID_PREFIX */

typedef enum {
    JOB_QUEUED, JOB_RUNNING,
    JOB_DONE, JOB_KILLED_TIMEOUT, JOB_KILLED_SIGNAL, JOB_CANCELLED
} job_state_t;

typedef struct {
    int         num;            /* 7 for T12-7                                 */
    job_state_t state;
    int         code;           /* exit code (DONE) or signal (KILLED_SIGNAL)  */
    int         timeout;        /* seconds, >= 1                               */
    int         prio;           /* 0..9                                        */
    time_t      submitted;      /* for FIFO order and aging                    */
    char        cmd[MAX_CMD + 1];
    /* runtime only, never journalled; set both to -1 / 0 in jobs_init: */
    int         worker;         /* workers[] slot running it, or -1            */
    int         cancel_requested;
} job_t;

/* Replay jobs.log (journal_read_open / journal_next / apply), turn every
 * RUNNING job back into QUEUED, set the next id after the highest seen,
 * open the journal for appending. No file = empty table. 0 / -1. */
int    jobs_init(const char *journal_path);

/* New QUEUED job with the next id. Appends "SUBMIT T12-n t p cmd" FIRST,
 * then adds it to the table. NULL if the journal line could not be written. */
job_t *jobs_submit(int timeout, int prio, const char *cmd);

job_t *jobs_find(int num);      /* NULL if never issued                        */
int    jobs_count(void);        /* for loops: jobs_at(0) .. jobs_at(count-1)   */
job_t *jobs_at(int i);

/* THE one function that changes a state: appends "STATE T12-n <state>"
 * FIRST, then changes the record. -1 (and no change) if the journal failed.
 * Must allow RUNNING -> QUEUED (worker lost) as well as the normal moves. */
int    jobs_set_state(job_t *j, job_state_t st, int code);

int    jobs_is_final(const job_t *j);   /* DONE, KILLED_*, CANCELLED */

/* "QUEUED", "RUNNING", "DONE 3", "KILLED TIMEOUT", "KILLED SIGNAL 9",
 * "CANCELLED": the exact text after the id in `client status`. */
void   jobs_state_text(const job_t *j, char *buf, size_t size);

/* The reverse, used for REPORT lines and journal replay. 0 / -1. */
int    jobs_parse_state(const char *text, job_state_t *st, int *code);

/* out/T12-n: write (creating out/ if needed) and read back.
 * load returns malloc'd bytes and their count, or NULL if there is no file. */
int    jobs_save_output(int num, const char *data, size_t n);
char  *jobs_load_output(int num, size_t *n);
```

### 3.2 `src/scheduler.h` (Amir)

```c
#include <time.h>
#include "jobs.h"

/* Returns the QUEUED job that should run next, or NULL if none.
 * Called with table_lock held; walks jobs_at(0..jobs_count()-1).
 * Must not change anything: the server marks the job RUNNING itself.
 * FIFO = smallest num. May print trace lines with log_event() from server.h. */
job_t *sched_next(time_t now);
```

### 3.3 What `src/journal.h` does, and what that means for `jobs.c`

Checked by running the given header (it stays unchanged):

| Behaviour of `journal.h` | Consequence for `jobs.c` |
|--------------------------|--------------------------|
| `journal_read_open` returns `-1` when `jobs.log` does not exist; `journal_next(-1, …)` then returns `0` and `journal_read_close(-1)` does nothing | `jobs_init` needs no special case for the first start: the replay loop simply runs zero times |
| `journal_next` drops a last line without `\n` (the server died while writing it) | a torn `SUBMIT` means the client never got its id, so losing that job is correct |
| `journal_open` cuts that torn tail off before the first new line | open the journal for appending **after** the replay, as Details 2 §2 shows |
| `journal_append` refuses an empty line, a line with `\n`, or a line longer than 4095 bytes (`JOURNAL_LINE` − 1) | `MAX_CMD` = 3800 keeps `SUBMIT T12-n <timeout> <prio> <cmd>` under the limit; the server already rejects longer commands with `ERR command too long` |
| `journal_append` does one `write` of the whole line, then `fsync` | the line survives `kill -9` and a power cut; it costs a disk flush per change, so do not append lines that are not state changes |
| `journal_next` cuts a line longer than its buffer instead of failing | always pass a buffer of `JOURNAL_LINE` bytes |

## 4. Event lines (stdout)

Details 1 §5.2 wants one line per event. The server prints:

```
server: listening on port 5000
server: worker 1 connected, K=1
server: job T12-1 accepted: echo hello
server: sched[AGING]: pick T12-1 (prio=0, wait=0s, eff=0, queued=1)
server: job T12-1 sent to worker 1 (busy 1/1)
server: job T12-1 finished: DONE 0
server: job T12-2 cancelled
server: job T12-3 requeued
server: worker 1 disconnected
server: shutting down
```

The `sched[...]` lines come from `sched_next()` in `scheduler.c` (through `log_event`): one line for every job it picks, `sched[AGING]` by default and `sched[FIFO]` when built with `-DSCHED_POLICY_FIFO`. They are the trace for report section 3. Error lines, for example `server: job T12-4: no REPORT within 5 s, marked CANCELLED` or `server: worker 2: REPORT for T12-9 ignored (not its job)`, use the same prefix.

## 5. Known limits

- A worker that stops reading its socket can make a `RUN` or `CANCEL` send block while `table_lock` is held. RUN lines are short and the socket buffer is large, so this needs a stuck worker; it is the price of the simple "all worker writes under one lock" rule.
- At most `MAX_WORKERS` (16) workers and `MAX_K` (64) slots per worker.
- One thread per connection: fine for the 8+ clients the contract asks for.
