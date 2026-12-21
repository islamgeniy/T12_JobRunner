# Protocol

The full contract is `docs/protocol.md` in the repository (owner: Islam). This page is a summary
with links into the code.

## Framing

- Every message is **one line of text ending in `\n`**; words are separated by one space.
  Sent with [[send_line]], received with [[recv_line]] (byte by byte, so it never reads into the
  next message).
- The job command is always the **last field** and takes the rest of the line, so it may contain
  spaces. Split with [[cut_word]].
- Binary job output is sent as a **length** in the line (`OK <nbytes>`,
  `REPORT <id> <nbytes> …`) followed by exactly that many raw bytes ([[send_all]],
  [[recv_bytes]]).
- Limits: a line ≤ [[MAX_LINE]], a command ≤ [[MAX_CMD]], output ≤ [[MAX_OUTPUT]].
- All three programs ignore `SIGPIPE` ([[ignore_sigpipe]]), so writing to a closed socket returns
  an error instead of killing the process.

## Client ↔ server: one request, one reply

| Request | Replies | Handled by |
|---|---|---|
| `SUBMIT <timeout> <prio> <cmd>` | `OK T12-7` · `ERR bad timeout` · `ERR bad priority` · `ERR command too long` · `ERR journal` | [[do_submit]] |
| `STATUS <id>` | `OK T12-7 <state>` · `UNKNOWN T12-7 UNKNOWN` | [[do_status]] |
| `CANCEL <id>` | `OK T12-7 CANCELLED` · `NO T12-7 ALREADY FINISHED` · `UNKNOWN …` · `ERR journal` | [[do_cancel]] |
| `FETCH <id>` | `OK <nbytes>` + bytes · `NO T12-7 NOT FINISHED` · `UNKNOWN …` | [[do_fetch]] |
| anything else | `ERR bad request` | [[handle_client_request]] |

The first word decides the client's exit code; the rest is printed as it is ([[show_reply]]):
`OK` → 0, `NO` → 1, `UNKNOWN` → 2, `ERR` → 4, connection problems → 3 ([[EXIT_*]]).

## Worker ↔ server: one long connection

| Direction | Message | Sent by | Handled by |
|---|---|---|---|
| W → S | `HELLO <K>` | [[worker.c:main]] | [[connection_thread]] → [[run_worker_session]] |
| S → W | `RUN <id> <timeout> <cmd>` | [[dispatch]] | [[handle_server_message]] → [[start_job]] |
| S → W | `CANCEL <id>` | [[cancel_running_job]] | [[worker.c:cancel_job]] |
| W → S | `REPORT <id> <nbytes> <state>` + bytes | [[worker.c:finish_job]] | [[do_report]] |
| W → S | `BYE` | [[shut_down]] | [[serve_worker]] |

`nbytes` comes **before** the state because a state has one to three words
(`DONE 0`, `KILLED TIMEOUT`, `KILLED SIGNAL 9`). The worker does not answer `RUN`: the job is
`RUNNING` from the moment the server sends it.

## The journal `jobs.log`

| Line | Written by | When |
|---|---|---|
| `SUBMIT <id> <timeout> <prio> <cmd>` | [[jobs_submit]] | before the client gets `OK <id>` |
| `STATE <id> <state>` | [[jobs_set_state]] | before any reply and before `RUN` is sent |

Read back at start by [[jobs_init]] through [[apply]].

## The six state texts

The same text is used on the wire, in the journal and in `client status` output — one function
writes it ([[state_to_text]]) and one parses it ([[jobs_parse_state]]):

`QUEUED` · `RUNNING` · `DONE <code>` · `KILLED TIMEOUT` · `KILLED SIGNAL <n>` · `CANCELLED`
