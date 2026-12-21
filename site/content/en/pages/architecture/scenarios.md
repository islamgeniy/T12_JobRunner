# Failure scenarios

What happens when things go wrong — and which code makes it safe. Each scenario is also a row of
the test table.

## Cancel a running job (row 5)

```mermaid
sequenceDiagram
  participant C as client
  participant S as server (client thread)
  participant W as worker
  participant P as job group
  C->>S: CANCEL T12-5
  S->>S: lock · cancel_requested = 1
  S->>W: CANCEL T12-5 (under the lock)
  S->>S: wait on table_changed (≤ 5 s, lock released)
  W->>P: kill(-pgid, SIGKILL), reason = CANCEL
  P-->>W: SIGCHLD → waitpid
  W->>S: REPORT T12-5 0 CANCELLED (worker thread)
  S->>S: jobs_set_state(CANCELLED) · broadcast
  S->>C: OK T12-5 CANCELLED
```

The client is answered **after** the worker killed the group, so `pgrep` right after `cancel`
finds nothing. Code: [[server.c:cancel_job]], [[cancel_running_job]], [[worker.c:cancel_job]],
[[kill_job]], [[state_text]], [[server.c:finish_job]].

- **Queued job:** cancelled at once, no worker involved ([[mark_cancelled]]).
- **Already finished:** `NO T12-5 ALREADY FINISHED`. Also when the job finished by itself just
  before the kill — the worker reports its real status, and [[cancel_running_job]] answers
  "too late".
- **No `REPORT` within 5 s:** the server marks it `CANCELLED` itself. A late `REPORT` still saves
  the output but keeps the state ([[server.c:finish_job]]).

## Timeout (row 4)

The worker computes `deadline_ms` when it starts a job ([[start_job]]) and sleeps in `poll()` no
longer than the nearest deadline ([[poll_timeout]]). When the time is up, [[check_timeouts]] calls
[[kill_job]] with reason `KILL_TIMEOUT`, which kills the **whole process group** — so
`sh -c "sleep 100"` leaves no `sleep` behind. `waitpid` then says "killed by `SIGKILL`", and
[[state_text]] turns the remembered reason into `KILLED TIMEOUT`.

## A worker dies or disconnects

The worker's connection thread sees EOF in [[serve_worker]] and calls [[unregister_worker]] →
[[release_jobs_of]]: each job it was running goes back to `QUEUED` (another worker will run it) or
becomes `CANCELLED` if a client was waiting for a cancel. The slot is freed and the dispatcher is
woken.

## `SIGTERM` on the worker (row 12)

[[on_sigterm]] only sets [[got_sigterm]] and writes to the self-pipe. The main loop then calls
[[shut_down]]: kill every job (reason `KILL_SHUTDOWN` → `KILLED SIGNAL 9`), reap each one, send each
`REPORT`, send `BYE`, exit. Socket writes give up after [[SHUTDOWN_SEND_S]], so the whole path ends
within 2 s.

## `SIGTERM` on the server (row 12)

[[on_termination_signal]] writes one line and calls `_exit(0)` — nothing else is safe in a signal
handler, and nothing else is needed: every journal line is already on disk. Thanks to
`SO_REUSEADDR` ([[server_listen]]) a new server can bind the same port immediately.

## `kill -9` on the server: nothing is lost (row 13)

```mermaid
flowchart LR
  A["jobs.log<br>SUBMIT T12-1 …<br>STATE T12-1 RUNNING<br>STATE T12-1 DONE 0<br>SUBMIT T12-2 …<br>STATE T12-2 RUNNING<br>SUBMIT T12-3 …"]
  B["jobs_init()<br>replay every line with apply()"]
  C["table:<br>T12-1 DONE 0<br>T12-2 RUNNING → QUEUED (journalled)<br>T12-3 QUEUED<br>next id = 4"]
  A --> B --> C
```

`SIGKILL` cannot be caught: no handler, no cleanup. It does not matter, because:

1. every change was written with `fsync` **before** anyone was told ([[journal_append]],
   [[jobs_set_state]]);
2. a half-written last line is cut by [[journal_open]] and skipped by [[journal_next]];
3. at start, [[jobs_init]] replays the journal through [[apply]] — the same function the live
   server used — so the table is rebuilt exactly;
4. a job that was `RUNNING` goes back to `QUEUED` and runs again (so a job may run twice; the
   report discusses `echo x >> counter.txt` as an example where that matters);
5. ids continue after the highest one seen ([[next_num]]), so a new job never reuses an old id;
6. outputs were written atomically (temp file + `rename`, [[jobs_save_output]]) **before** the
   final `STATE` line, so a `DONE` job always has its output.

## A silent client (row 8)

A client that connects and says nothing holds only its own thread. Its socket has a 30 s receive
timeout ([[CLIENT_IDLE_SEC]], [[set_recv_timeout]]), after which [[connection_thread]] closes it.
Other clients are served in parallel the whole time.
