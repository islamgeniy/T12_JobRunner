# How it connects — overview

## Three programs, one protocol

```mermaid
flowchart TB
  subgraph CLIENT["client (Islam)"]
    cl["client.c"]
  end
  subgraph SERVER["server"]
    sv["server.c<br>threads, sockets, dispatch<br>(Islam)"]
    sc["scheduler.c<br>which job next<br>(Amir)"]
    jb["jobs.c<br>job table + journal<br>(Abdulloh)"]
    log[("jobs.log")]
    out[("out/T12-n")]
    sv -- "sched_next()" --> sc
    sc -- "jobs_at() / jobs_count()" --> jb
    sv -- "jobs_submit() / jobs_set_state()<br>jobs_find() …" --> jb
    jb -- "journal_append()" --> log
    jb -- "jobs_save_output()" --> out
  end
  subgraph WORKER["worker (Mirakbar)"]
    wk["worker.c<br>poll() loop"]
    sh[["/bin/sh -c cmd<br>(own process group)"]]
    wk -- "fork + exec" --> sh
    sh -- "pipe: stdout + stderr" --> wk
  end
  cl -- "SUBMIT · STATUS · CANCEL · FETCH" --> sv
  sv -- "OK · NO · UNKNOWN · ERR" --> cl
  wk -- "HELLO K · REPORT · BYE" --> sv
  sv -- "RUN · CANCEL" --> wk
  P{{"protocol.c — send_line / recv_line / send_all / recv_bytes<br>(used by all three programs)"}}
  P -.- cl
  P -.- sv
  P -.- wk
```

- The **client** is short-lived: one request, one reply, exit ([[client.c:main]]).
- The **worker** keeps one long connection to the server and runs up to `K` jobs at once
  ([[worker.c:main]]).
- The **server** is the only program that knows all jobs. Inside it, three components owned by
  three people meet through two small contracts: `scheduler.h` (one function, [[sched_next]]) and
  `jobs.h` (the table API, see [Job table and journal](../code/jobs.md)).
- Every network read and write goes through `protocol.c` ([[send_line]], [[recv_line]],
  [[send_all]], [[recv_bytes]]).

## Who decides what

| Question | Answered by | Owner |
|---|---|---|
| **When** is a job sent? | [[dispatcher_thread]] — as soon as a job is queued and a slot is free | Islam |
| **Which** job is sent? | [[sched_next]] — priority with aging | Amir |
| **Where** does it run? | [[least_busy_free_worker]] — the least busy worker with a free slot | Islam |
| **How** does it run? | [[start_job]] + [[child_exec]] — `fork`, own group, pipe, `exec` | Mirakbar |
| **How did it end?** | [[state_text]] — exit code, timeout, cancel or signal | Mirakbar |
| **Is it safe on disk?** | [[jobs_set_state]] — journal first, then the table | Abdulloh |
| **Does it all work?** | [[run_all.sh:header|tests/run_all.sh]] — 13 rows | Bulat |
| **Does it build?** | [[Makefile:all|make]] | Jamoliddin |

## Three rules that hold the design together

1. **Journal first, answer last.** No client is told about a change before the change is in
   `jobs.log` with `fsync` ([[jobs_submit]], [[jobs_set_state]], [[journal_append]]). This is why a
   `kill -9` on the server loses no accepted job.
2. **One lock for all shared server data, never held while talking to a client.**
   [[table_lock]] protects the job table, the [[workers]] array and every write to a worker
   socket. See [Server threads and locking](threads.md).
3. **One thread writes to each socket at a time.** In the server that is guaranteed by the lock
   ([[send_to_worker]]); in the worker, by having only one thread ([[worker.c:main]]). So a
   `REPORT` (a line plus raw bytes) is never mixed with another message.

## Where to go next

- [Life of a job](lifecycle.md) — one job from `submit` to `fetch`, function by function.
- [Server threads and locking](threads.md) — who waits for whom.
- [Failure scenarios](scenarios.md) — cancel, timeout, a worker dies, `kill -9` on the server.
- [Protocol](protocol.md) — every message on the wire.
- [Call graph](callgraph.md) — every call that crosses a module boundary, generated from the code.
