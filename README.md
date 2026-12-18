# SOC 3010 Operating Systems — Term Project, Team 12

**Team:** 12 · **Team leader:** Islam · SOC 3010 Operating Systems, Inha University in Tashkent, Fall 2026

A small distributed **job runner** in C for Ubuntu Linux. A job is a shell command that someone wants run on another computer.

| Program | What it does |
|---------|--------------|
| `client` | Submits a job, asks for its status, cancels it or fetches its output. One request, one reply, exit. |
| `server` | Always running. Accepts clients and workers, keeps the job queue, picks the next job for a free worker, and writes every change to the journal `jobs.log` first, so no accepted job is lost if it is killed. |
| `worker` | Runs on another machine. Connects to the server, runs each job with `fork` + `exec("/bin/sh", "-c", cmd)`, captures its output, enforces its timeout and reports its exit status. |

Job ids start with the team number: `T12-1`, `T12-2`, …

## Owners

| # | Component | Owner |
|---|-----------|-------|
| 1 | Protocol, client and server | Islam |
| 2 | Scheduler and policy | Amir |
| 3 | Worker and limits | Mirakbar |
| 4 | Durability and recovery | Abdulloh |
| 5 | Operations and report | Jamoliddin |
| 6 | Testing and load | Bulat |

Files, branches and responsibilities of each owner: [OWNERS.md](OWNERS.md).

## Build and run

Ubuntu 22.04 / 24.04 with `build-essential`:

```sh
make                              # builds ./server ./worker ./client
make clean                        # removes them

./server 5000                     # server on port 5000
./worker <server-ip> 5000 [K]     # K = jobs at once, default 1
./client <server-ip> 5000 <verb> ...
```

## Client contract

The first line of standard output and the exit code must match exactly.

| Command | First line of output | Exit code |
|---------|----------------------|-----------|
| `submit "<command>" <timeout> [priority]` | the job id, e.g. `T12-7` | 0 |
| `status <id>` | `<id> QUEUED` · `RUNNING` · `DONE <code>` · `KILLED TIMEOUT` · `KILLED SIGNAL <n>` · `CANCELLED` | 0 |
| `cancel <id>` | `<id> CANCELLED` or `<id> ALREADY FINISHED` | 0 · 1 |
| `fetch <id>` | the job's output, byte for byte (not finished: `<id> NOT FINISHED` on stderr) | 0 · 1 |
| any verb with an unknown id | `<id> UNKNOWN` | 2 |

Server unreachable: `client: cannot connect to <host>:<port>` on stderr, exit code 3.

## Course files: `net.h` and `journal.h`

- `src/net.h` and `src/journal.h` are given by the course and kept **unchanged** (Details 2 §8).
- Do **not** add `-std=c99` to the compiler flags (Details 2 §3): strict C99 mode hides `ftruncate`, which `journal.h` uses. GCC 13 on Ubuntu 24.04 then warns about an implicit declaration; GCC 14 and later stop with an error.
- The server uses `server_listen` from `net.h` (it sets `SO_REUSEADDR`). It does **not** use `server_accept`, which exits the program on any `accept` error such as `EINTR`.
- Network reads and writes go through `src/protocol.c`: `client_connect` exits with 1 where the contract needs 3, and `read_line` takes a half line for a whole message (details in `docs/protocol.md` §6).

## Documentation

| File | Contents |
|------|----------|
| [OWNERS.md](OWNERS.md) | who owns which files and branch, what each owner delivers, repository layout |
| [CONTRIBUTING.md](CONTRIBUTING.md) | branches, commits, pull requests, git cheat sheet (in Russian, for the team) |
| [SCHEDULE.md](SCHEDULE.md) | team milestones and course deadlines |
| [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md) | how the team works together; academic integrity |
| [SECURITY.md](SECURITY.md) | the server runs any command: where it is safe to run it; how to report a problem |
| [docs/protocol.md](docs/protocol.md) | wire format between client, server and worker; journal line format |
| [docs/server.md](docs/server.md) | server threads and locking; the contract with `jobs.h` and `scheduler.h` |

## AI disclosure

The course allows AI tools if their use is disclosed (Syllabus). Grades are decided by what each student can explain and change in person.

<!-- Keep this list honest and up to date until the upload. -->
- Tool: Claude (Anthropic), as a study aid and coding assistant.
- Used for: drafts of the documentation (`README.md`, `OWNERS.md`, `CONTRIBUTING.md`, `docs/protocol.md`, `docs/server.md`), drafts of the protocol and client code (`src/protocol.*`, `src/client.c`), a draft of the server (`src/server.*`), the contract fix of the job table (`src/jobs.*`), the `Makefile` and drafts of the report (`report/report.md`), explanations of course topics.
- Every component owner has gone through their code and can explain and change it at the fair.
