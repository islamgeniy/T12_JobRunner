# Life of a job

One job, `echo hello` with a 10 s timeout, from `submit` to `fetch`. Every step links to the code
that does it.

## Sequence

```mermaid
sequenceDiagram
  autonumber
  participant C as client
  participant CT as server: connection thread
  participant J as jobs.c + jobs.log
  participant D as server: dispatcher
  participant WT as server: worker thread
  participant W as worker
  participant P as job (sh -c)

  C->>CT: SUBMIT 10 0 echo hello
  CT->>J: jobs_submit() → journal "SUBMIT T12-1 10 0 echo hello" (fsync)
  CT-->>D: broadcast table_changed
  CT->>C: OK T12-1
  D->>J: sched_next() picks T12-1
  D->>J: jobs_set_state(RUNNING) → journal "STATE T12-1 RUNNING"
  D->>W: RUN T12-1 10 echo hello
  W->>P: fork · setpgid · dup2(pipe) · exec /bin/sh -c
  P-->>W: "hello\n" through the pipe, then exit 0
  W->>W: SIGCHLD → self-pipe → waitpid · pipe EOF
  W->>WT: REPORT T12-1 6 DONE 0 + "hello\n"
  WT->>J: jobs_save_output() → out/T12-1 (fsync, rename)
  WT->>J: jobs_set_state(DONE 0) → journal "STATE T12-1 DONE 0"
  WT-->>D: broadcast table_changed (slot free)
  C->>CT: FETCH T12-1  (a new connection)
  CT->>J: jobs_load_output()
  CT->>C: OK 6 + "hello\n"
```

## Step by step

| # | What happens | Code |
|---|---|---|
| 1 | The client checks its arguments and builds the line | [[build_submit]], [[send_line]] |
| 2 | The server's main thread accepts the connection and starts a thread | [[accept_forever]], [[connection_thread]] |
| 3 | The first line is not `HELLO`, so it is a client request | [[handle_client_request]], [[do_submit]] |
| 4 | The job is journalled **before** it exists in the table | [[server.c:add_job]], [[jobs_submit]], [[journal_append]], [[apply]] |
| 5 | The id is sent only now | [[do_submit]] |
| 6 | The dispatcher wakes, finds a free worker and asks the policy | [[dispatcher_thread]], [[least_busy_free_worker]], [[sched_next]] |
| 7 | `RUNNING` is journalled, then `RUN` is sent | [[dispatch]], [[jobs_set_state]], [[send_to_worker]] |
| 8 | The worker forks the job into its own process group | [[handle_server_message]], [[start_job]], [[child_exec]] |
| 9 | Output is read as it comes, the timeout is watched | [[read_output]], [[check_timeouts]], [[poll_timeout]] |
| 10 | The child exits, `SIGCHLD` wakes the loop, the child is reaped | [[on_sigchld]], [[wake_main_loop]], [[reap_children]], [[on_reaped]] |
| 11 | Reaped **and** pipe at EOF → `REPORT` | [[report_finished]], [[state_text]], [[worker.c:finish_job]] |
| 12 | The server saves the output **before** journalling `DONE` | [[do_report]], [[read_report]], [[jobs_save_output]], [[server.c:finish_job]] |
| 13 | `STATUS` / `FETCH` read the table and the file | [[do_status]], [[do_fetch]], [[jobs_load_output]] |
| 14 | The client prints the bytes and exits 0 | [[show_reply]], [[copy_output]] |

## The states of a job

```mermaid
stateDiagram-v2
  [*] --> QUEUED: SUBMIT (journal SUBMIT)
  QUEUED --> RUNNING: dispatch()
  QUEUED --> CANCELLED: CANCEL while queued
  RUNNING --> QUEUED: worker lost / server restart
  RUNNING --> DONE: exited (code = exit status)
  RUNNING --> KILLED_TIMEOUT: worker killed it at the deadline
  RUNNING --> KILLED_SIGNAL: signal n (SIGTERM on worker → 9)
  RUNNING --> CANCELLED: CANCEL while running
  DONE --> [*]
  KILLED_TIMEOUT --> [*]
  KILLED_SIGNAL --> [*]
  CANCELLED --> [*]
```

The arrows are exactly [[transition_ok]]. Every arrow is one call of [[jobs_set_state]] and one
`STATE` line in `jobs.log`; a final state never changes again, even during replay.

| Arrow | Who calls `jobs_set_state` |
|---|---|
| QUEUED → RUNNING | [[dispatch]] |
| QUEUED → CANCELLED | [[mark_cancelled]] from [[server.c:cancel_job]] |
| RUNNING → final | [[server.c:finish_job]] after a `REPORT` |
| RUNNING → CANCELLED (no report in 5 s) | [[cancel_running_job]] |
| RUNNING → QUEUED / CANCELLED (worker lost) | [[release_jobs_of]] |
| RUNNING → QUEUED (restart) | [[jobs_init]] |
