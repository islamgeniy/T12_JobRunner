# Server threads and locking

## The threads

```mermaid
flowchart TB
  M["main thread<br>load_job_table() · server_listen() · accept_forever()"]
  D["dispatcher thread<br>dispatcher_thread()"]
  subgraph per connection [one detached thread per connection]
    C1["client thread<br>one request → one reply → close"]
    C2["client thread"]
    W1["worker thread<br>serve_worker(): REPORT / BYE until it leaves"]
    W2["worker thread"]
  end
  M -- "start_detached_thread()" --> D
  M -- "accept() → start_detached_thread()" --> C1 & C2 & W1 & W2
  L{{"table_lock + table_changed<br>job table · workers[] · writes to worker sockets"}}
  D <--> L
  C1 <--> L
  C2 <--> L
  W1 <--> L
  W2 <--> L
```

| Thread | Started by | Lives | Does |
|---|---|---|---|
| main | the OS | forever | rebuild the table ([[load_job_table]]), listen, accept ([[accept_forever]]) |
| dispatcher | [[server.c:main]] | forever | send queued jobs to free slots ([[dispatcher_thread]]) |
| client connection | [[accept_forever]] | one request | [[connection_thread]] → [[handle_client_request]] |
| worker connection | [[accept_forever]] | until the worker leaves | [[connection_thread]] → [[run_worker_session]] → [[serve_worker]] |

All connection threads are **detached** ([[start_detached_thread]]): they free themselves when
they end, nobody joins them. A slow or silent client blocks only its own thread, and its receive
timeout ([[CLIENT_IDLE_SEC]]) ends it.

## One mutex, one condition variable

[[table_lock]] protects three things:

- the job table (every `jobs_*` call),
- the [[workers]] array (`busy`, `in_use`…),
- **every write to a worker socket** ([[send_to_worker]]), so `RUN` from the dispatcher and
  `CANCEL` from a client thread never interleave on one socket.

[[table_changed]] means "something changed, look again".

| Who broadcasts `table_changed` | Why |
|---|---|
| [[server.c:add_job]] | a new job is queued |
| [[register_worker]] | new free slots |
| [[server.c:finish_job]] | a slot is free and a job is final |
| [[unregister_worker]] | jobs were requeued or cancelled |

| Who waits on it | For what | Max wait |
|---|---|---|
| [[dispatcher_thread]] via [[wait_for_change]] | a queued job **and** a free slot | [[DISPATCH_TICK_SEC]] (aging needs time to pass) |
| [[cancel_running_job]] | the cancelled job to become final | [[CANCEL_WAIT_SEC]] |

## The rules

1. **Never talk to a client while holding the lock.** Copy what you need, unlock, then reply
   ([[do_status]], [[do_fetch]]). A slow client must not stop the whole server — *a lock protects
   data, not time*.
2. **A `job_t *` is valid only while the lock is held.** After any wait, find the job again by its
   number ([[cancel_running_job]] calls [[jobs_find]] after every wake-up).
3. **Every wait is timed and inside a loop**, so a missed wake-up can only delay, never hang.
4. **Disk work for outputs is done without the lock** ([[do_report]] calls [[jobs_save_output]]
   before [[server.c:finish_job]] takes the lock; [[do_fetch]] reads after unlocking).
5. **Writes to a worker socket happen under the lock; reads only in that worker's own thread.**

Why is one big lock enough? Every critical section is short (a few memory operations and at most
one `fsync`ed journal line), so contention is small — and with one lock there is no lock order and
therefore **no deadlock**. As a bonus the journal stays in order: the order of lines in `jobs.log`
is the order in which the lock was taken.

## The worker has no threads at all

The worker solves the same "many things at once" problem differently: one thread and `poll()`
over the server socket, every job's pipe, and a **self-pipe** that signal handlers write to
([[self_pipe]], [[wake_main_loop]]). Since only that thread writes to the socket, it needs no lock.
See the [Worker](../code/worker.md) page.
