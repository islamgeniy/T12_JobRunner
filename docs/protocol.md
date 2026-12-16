# Protocol — v0.5

Owner: **Islam** · branch `protocol-client` · files `src/protocol.h`, `src/protocol.c`, `src/client.c`

This document is the contract between the three programs. Everything that goes over the network is described here. To change the protocol, change this file first (through a PR), then the code.

---

## 1. General rules

| Rule | Value |
|------|-------|
| Transport | TCP. Client → server and worker → server: the side "outside" always connects; the server only listens (`./server <port>`). |
| Message | **One line of text ending in `\n`.** Words are separated by **one space**. |
| Reading | A line is read **in a loop** until `\n` arrives: one `write` is not one `read`, TCP may split or join messages. |
| Line length | At most `MAX_LINE = 4096` bytes including `\n`. A longer line is an error and the connection is closed. |
| Job command | Always the **last field**, and it takes **the whole rest of the line** (it may contain spaces, quotes, `\|`). Nobody splits it into words. |
| Command length | At most `MAX_CMD = 3800` bytes, so that the journal line `SUBMIT T12-7 10 0 <cmd>` fits into 4095 bytes (the limit of `journal_append`). |
| `\n` in a command | Not allowed. `client` refuses to send such a command. |
| Binary data | Only job output. It is sent as a **header line with the length** `<nbytes>\n`, followed by **exactly** `nbytes` raw bytes (length prefix). No line end follows them. |
| Job id | `T<team>-<n>`, for example `T12-7` (`JOB_ID_PREFIX` = `"T12-"`). `n` starts at 1 and is never reused. |
| SIGPIPE | Writing to a socket that the other side has closed **kills the process** with `SIGPIPE` by default. All three programs call `ignore_sigpipe()` at the start (`sigaction` with `SIG_IGN`), so `write` just returns `-1`. |

### Job states

The state text is **exactly** the text that `client status` prints after the id:

| State | Meaning | Final? |
|-------|---------|--------|
| `QUEUED` | in the queue, waiting for a free slot | no |
| `RUNNING` | sent to a worker | no |
| `DONE <code>` | ended by itself, `<code>` is the exit code | yes |
| `KILLED TIMEOUT` | killed by the worker because of the timeout | yes |
| `KILLED SIGNAL <n>` | killed by signal `<n>` for another reason (including `SIGTERM` on the worker → `KILLED SIGNAL 9`) | yes |
| `CANCELLED` | cancelled with `cancel` | yes |

---

## 2. Client ↔ Server

One request, one reply, then the client closes the connection.

### 2.1 Requests (client → server)

| Request | Fields | Example |
|---------|--------|---------|
| `SUBMIT <timeout> <priority> <command>` | `timeout` 1..`MAX_TIMEOUT` (1000000) seconds, `priority` 0..`MAX_PRIORITY` (9); the client sends 0 when no priority is given | `SUBMIT 10 0 sort big.txt` |
| `STATUS <id>` | | `STATUS T12-7` |
| `CANCEL <id>` | | `CANCEL T12-7` |
| `FETCH <id>` | | `FETCH T12-7` |

### 2.2 Replies (server → client)

A reply is one line: **the first word is the result**, everything after it is **text that the client prints as it is**.

| First word | The client prints the rest of the line to | Client exit code |
|------------|-------------------------------------------|------------------|
| `OK` | stdout | 0 |
| `NO` | stdout (stderr for `FETCH`) | 1 |
| `UNKNOWN` | stdout | 2 |
| `ERR` | stderr, as `client: server error: <rest>` | 4 |

Because of this rule the client knows nothing about job states: it prints what the server sent.

| Request | Possible replies |
|---------|------------------|
| `SUBMIT` | `OK T12-7` · `ERR bad timeout` · `ERR bad priority` · `ERR command too long` · `ERR journal` (the line could not be written to `jobs.log`, the job was not created) |
| `STATUS` | `OK T12-7 QUEUED` · `OK T12-7 RUNNING` · `OK T12-7 DONE 0` · `OK T12-7 KILLED TIMEOUT` · `OK T12-7 KILLED SIGNAL 9` · `OK T12-7 CANCELLED` · `UNKNOWN T12-7 UNKNOWN` |
| `CANCEL` | `OK T12-7 CANCELLED` · `NO T12-7 ALREADY FINISHED` · `UNKNOWN T12-7 UNKNOWN` · `ERR journal` |
| `FETCH` | `OK <nbytes>` + exactly `nbytes` bytes of output · `NO T12-7 NOT FINISHED` · `UNKNOWN T12-7 UNKNOWN` |
| anything not understood | `ERR bad request` |

For `FETCH` with `OK`, the client writes to stdout **only** the `nbytes` bytes of output and adds nothing (no `OK`, no extra `\n`).

### 2.3 Errors the client handles itself

| Situation | The client prints to stderr | Exit code |
|-----------|-----------------------------|-----------|
| cannot connect | `client: cannot connect to <host>:<port>` | **3** (contract) |
| the request could not be sent | `client: cannot send request` | 3 |
| the server closed the connection without a reply | `client: no reply from server` | 3 |
| the reply starts with an unknown word, or a bad `<nbytes>` | `client: bad reply from server` | 3 |
| the server closed the connection before all `FETCH` bytes arrived | `client: output cut short by server` | 3 |
| wrong number of arguments, unknown verb, bad id | `usage: ...` | 4 |
| empty command, longer than `MAX_CMD`, or with `\n` | `client: command must be 1..3800 bytes, without newlines` | 4 |
| `timeout` not in 1..1000000 | `client: timeout must be a whole number of seconds >= 1` | 4 |
| `priority` not in 0..9 | `client: priority must be 0..9` | 4 |

---

## 3. Worker ↔ Server

The connection is long: the worker connects once and keeps it until it exits.

| Direction | Message | When | Example |
|-----------|---------|------|---------|
| W → S | `HELLO <K>` | the first message after connecting; `K` is 1..64 (`MAX_K`), otherwise the server closes the connection | `HELLO 2` |
| S → W | `RUN <id> <timeout> <command>` | the worker has a free slot and the policy picked a job | `RUN T12-7 10 sort big.txt` |
| S → W | `CANCEL <id>` | a client cancelled a job that is `RUNNING` on this worker | `CANCEL T12-7` |
| W → S | `REPORT <id> <nbytes> <state>` + `nbytes` bytes of output | the job ended (in any way) | `REPORT T12-7 6 DONE 0` + `hello\n` |
| W → S | `BYE` | the worker exits on `SIGTERM`, after all `REPORT`s | `BYE` |

Notes:
- `<state>` in `REPORT` is a final state from the table in §1 (`DONE 3`, `KILLED TIMEOUT`, `KILLED SIGNAL 9`, `CANCELLED`), the rest of the line. The server stores it **as it is**.
- `nbytes` comes **before** `state`, because a state has one, two or three words.
- The worker does not answer `RUN`: the server treats the job as `RUNNING` from the moment it sends it.
- A worker has `K` slots. The server counts a slot as busy when it sends `RUN` and as free again when the `REPORT` arrives.
- At most `MAX_WORKERS` (16) workers at once; the server closes the connection of one more.
- If a worker disappears without `BYE` (the connection breaks), the server sets its `RUNNING` jobs back to `QUEUED`, or to `CANCELLED` if a cancel was waiting for them (§4.2).
- The largest output is `MAX_OUTPUT = 16 MiB`. The worker cuts longer output, but **keeps reading the pipe to the end**, or the job would hang on a full pipe.

### 3.1 A long connection: how it differs from `greet` in HW2

The base is the same as HW2 4.1 (`greet_client`/`greet_server`): one connection, many lines, reading in a loop until `recv_line` returns 0. But `greet` has a strict "question → answer" order, while here messages go **both ways at any moment**: `RUN` and `CANCEL` from the server, `REPORT` from the worker. Hence two rules:

1. **On the server, several threads send to one worker socket**: the dispatcher sends `RUN`, a client thread sends `CANCEL`. Two `write`s from different threads could mix (like large writes to a pipe, Slide 8). The server therefore sends every message to a worker with `table_lock` held (`docs/server.md` §1). Only the worker's own connection thread reads from its socket.
2. **The worker reads the socket while its jobs run.** With K > 1, or to receive `CANCEL`, the worker cannot get stuck in `waitpid` for one job. `src/worker.c` uses one thread and one `poll()` loop over the server socket, the pipe of every job and a self-pipe for `SIGCHLD`/`SIGTERM`. Only that thread writes to the socket, so a `REPORT` (line + output bytes) is never mixed with another message.

---

## 4. Scenarios (who sends what)

### 4.1 A normal job

```
client                      server                          worker
  |-- SUBMIT 10 0 echo hello -->|                               |
  |<-------- OK T12-1 ----------|   (journal: SUBMIT)           |
  |                             |-- RUN T12-1 10 echo hello --->|
  |                             |   (journal: STATE RUNNING)    |  fork + exec
  |                             |<- REPORT T12-1 6 DONE 0 ------|
  |                             |<- "hello\n" (6 bytes) --------|
  |                             |   (out/T12-1 + journal: DONE) |
client2
  |-- STATUS T12-1 ------------>|
  |<-- OK T12-1 DONE 0 ---------|
client3
  |-- FETCH T12-1 ------------->|
  |<-- OK 6 ---------------------|
  |<-- "hello\n" ----------------|
```

### 4.2 Cancelling a running job

```
client                      server                          worker
  |-- CANCEL T12-5 ------------>|
  |                             |-- CANCEL T12-5 -------------->|  kill(-pgid, SIGKILL)
  |                             |<- REPORT T12-5 0 CANCELLED ---|  waitpid
  |<-- OK T12-5 CANCELLED ------|
```

The server answers the client **only after** the worker's `REPORT`. Otherwise test 5 (`pgrep` right after `cancel`) could still find a live `sleep`.

Race: if the job has already ended by itself, the worker sends `REPORT T12-5 ... DONE 0`, and the server answers the client `NO T12-5 ALREADY FINISHED`.

Cancelling a `QUEUED` job: the server sets its state to `CANCELLED` at once and answers `OK T12-5 CANCELLED`; the worker learns nothing.

**The worker disappears while the client waits for `REPORT`.** If the connection to the worker closes (EOF or an error) while a cancel is pending for its job, the server **itself** sets the job to `CANCELLED` with `jobs_set_state()` and answers the waiting client `OK T12-5 CANCELLED`. Without this rule the client would wait forever. The same happens if no `REPORT` arrives within 5 seconds (`CANCEL_WAIT_SEC`): the server answers `OK T12-5 CANCELLED`, and when the late `REPORT` for the already final job arrives, the server saves its output and keeps the state.

### 4.3 Part 2: the journal `jobs.log` (Details 2)

The line format is our own; Details 2 §3 suggests the same two kinds of lines. The journal is written by `src/jobs.c` (owner: Abdulloh), whose functions are listed in `docs/server.md` §3.1.

| Journal line | When it is written | Example |
|--------------|--------------------|---------|
| `SUBMIT <id> <timeout> <priority> <command>` | on `SUBMIT` from a client, **before** the reply `OK <id>` | `SUBMIT T12-7 10 0 sort big.txt` |
| `STATE <id> <state>` | on every state change, **before** the reply to the client and **before** `RUN` is sent to a worker | `STATE T12-7 RUNNING`, `STATE T12-7 DONE 0` |

Rules (Details 2 §2):
1. **The journal first, then everything else.** `jobs_set_state()` = `journal_append` → change the table → answer. If `journal_append` returned -1, the state is not changed and the client gets `ERR journal`.
2. **The final state is written after the output file.** On `REPORT` the server first writes the output to `out/<id>`, then the line `STATE <id> <final state>`.
3. **The command is the last field**, as on the network. `MAX_CMD = 3800` makes sure the line fits into 4095 bytes (the limit of `journal_append`).
4. **Server restart, in order:** `journal_read_open` → `apply()` for every line (it only changes the table and does **not** write to the journal; a line it does not understand is skipped) → `journal_read_close` → every `RUNNING` job becomes `QUEUED` → the next id = the highest number in the journal + 1 → `journal_open` → only now `server_listen`.
5. **A job may run twice** (before the crash and after it). For the report (Details 2 §5, section 4), an example of a command that must not run again: `echo x >> counter.txt`: after the second run the line is in the file twice.

---

## 5. Code: `src/protocol.h`

Shared functions for all three programs. Nobody calls `read`/`write` on a socket directly.

```c
#define MAX_LINE     4096               /* one message line, including '\n' */
#define MAX_CMD      3800               /* job command, fits into a journal line */
#define MAX_OUTPUT   (16 * 1024 * 1024) /* captured job output, bytes */
#define MAX_TIMEOUT  1000000            /* seconds; the minimum is 1 */
#define MAX_PRIORITY 9                  /* 0 (default, lowest) .. 9 (highest) */
#define JOB_ID_PREFIX "T12-"

/* SIGPIPE -> ignore (with sigaction): a write to a closed socket returns -1. 0 / -1. */
int ignore_sigpipe(void);

/* Connect to host:port. fd or -1. Unlike client_connect from net.h, it does NOT exit. */
int tcp_connect(const char *host, const char *port);

/* Writes all n bytes (a loop over write). 0 on success, -1 on error. */
int send_all(int fd, const void *data, size_t n);

/* Like printf, but to a socket, and adds '\n' itself.
   0, or -1 on error, if the text is too long or contains '\n'. */
int send_line(int fd, const char *fmt, ...);

/* Reads one line up to '\n' ONE BYTE AT A TIME (like read_line from net.h).
   1 - a line was read; 0 - the connection closed, a half line is dropped;
   -1 - error, or the line does not fit into out. */
int recv_line(int fd, char *out, size_t size);

/* Reads exactly n bytes. 0 / -1 (also if the connection closed earlier). */
int recv_bytes(int fd, void *out, size_t n);

/* Strict text -> number in [min, max]. 0 / -1. */
int parse_long(const char *s, long min, long max, long *out);

/* Splits a line in place at its first space: "STATUS T12-7" -> "STATUS", returns "T12-7".
   NULL if there is no space. */
char *cut_word(char *line);
```

Why `recv_line` reads one byte at a time: this way it never takes bytes of the next message. After the header `OK 6`, the next 6 bytes of output are still in the socket, and `recv_bytes` reads them directly. The price is one system call per byte, but protocol lines are short (tens of bytes), and the large output of `fetch` goes through `recv_bytes` in big chunks.

Since v0.3, `recv_line`, `recv_bytes` and `read_line` from `net.h` can be mixed on one socket: none of them reads more than it needs.

---

## 6. Link to the course (Slide 10, `net.h`)

- **Framing.** Slide 10 names two rules: "every message ends with `\n`" and "every message starts with its length", and adds: "HTTP uses both: lines for the headers, a length for the body". Our protocol works the same way: lines for commands, a length for job output.
- **`server_listen` from `net.h` suits the server:** it sets `SO_REUSEADDR`, so a new server starts on the same port at once (test 12).
- **`client_connect` from `net.h` does not suit the client:** on error it prints `connect: Connection refused` and calls `exit(1)` (checked). The contract requires `client: cannot connect to <host>:<port>` and code **3**. That is why `tcp_connect` exists.
- **`read_line` from `net.h` is replaced by `recv_line`.** A test showed what `read_line` does in two cases:
  - a client dies in the middle of `SUBMIT 10 0 sle`: `read_line` returns 15, so **the fragment counts as a command** (the server would create a job with a cut command); `recv_line` returns 0, and no job is created;
  - a line longer than the buffer: `read_line` **cuts it into several messages**; `recv_line` returns -1, and the connection is closed.

  This is the answer to the Details 1 question "A client dies half way through a submit. Where does your read loop handle that?": in the `got == 0` branch of `recv_line`.

---

## 7. Decisions

The open questions of the first drafts, and how they were decided:

1. **Where job output is kept.** On the server, in `out/<id>`; the file is written before the line `STATE <id> <final>` in the journal (§4.3, Details 2 §2). `FETCH` works after a server restart and after the worker has left.
2. **How the server serves many clients.** One thread per connection and one mutex `table_lock` for the job table and the worker slots (`docs/server.md` §1). With `fork` per client the job table would not be shared.
3. **Whether `CANCEL` waits for confirmation.** Yes: the client thread waits on the condition variable `table_changed` until the worker's `REPORT`, at most 5 s (§4.2).
4. **Priority with FIFO.** The `priority` field is always sent. A policy that does not need it ignores it (`scheduler.c` built with `-DSCHED_POLICY_FIFO`).
5. **Server exit on `SIGTERM`.** The handler does only async-signal-safe work (Slide 3, "safe work only: write, _exit, or set a flag"): `write(1, "server: shutting down\n", 22)` and `_exit(0)`; the OS closes the listening socket. Every journal line is already on disk. The server does not use `server_accept` from `net.h`, which exits the program on any `accept` error (such as `EINTR`); its own `accept` loop retries instead.

---

## Version history

| Version | What changed |
|---------|--------------|
| v0.1 | first draft: client ↔ server and worker ↔ server messages, framing, states |
| v0.2 | §3.1: rules for the long server ↔ worker connection (write mutex, the worker reads the socket while jobs run) |
| v0.3 | §5: `recv_line` reads one byte at a time, `reader_t` removed, `ignore_sigpipe()` added with `sigaction`. §6: link to Slide 10 and `net.h` (checked on the real file). §7 item 5: exit on SIGTERM |
| v0.4 | §4.2: the worker disappears or sends no `REPORT` within 5 s while the client waits for a cancel. §4.3: the `jobs.log` format and the restart order (Details 2). §2.2: `ERR journal`. §7 item 1 decided |
| v0.5 | Translated into English. Matched to the code: §2.1 and §5 add `MAX_TIMEOUT`, `MAX_PRIORITY`, `JOB_ID_PREFIX`, `cut_word`; §2.2 `ERR journal` for `CANCEL` and the `client: server error:` prefix; §2.3 all client error messages; §3 limits on `K` and workers, `CANCELLED` for a lost worker with a pending cancel; §3.1 one `table_lock` instead of a write mutex per socket, the worker's `poll()` loop; §4 `jobs_set_state()`; §7 all questions decided |
