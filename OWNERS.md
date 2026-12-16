# Who owns what

The owner is the person who explains their component at the fair and changes its code live. Anyone may read the code and suggest changes, but **we change somebody else's files only after agreeing with the owner**.

| # | Component | Owner | Branch | Files |
|---|-----------|-------|--------|-------|
| 1 | Protocol, client and server | Islam | `protocol-client` | `src/protocol.h`, `src/protocol.c`, `src/client.c`, `src/server.h`, `src/server.c`, `docs/protocol.md`, `docs/server.md` |
| 2 | Scheduler and policy | Amir | `scheduler` | `src/scheduler.h`, `src/scheduler.c` |
| 3 | Worker and limits | Mirakbar | `worker` | `src/worker.c` |
| 4 | Durability and recovery | Abdulloh | `durability` | `src/jobs.h`, `src/jobs.c` |
| 5 | Operations and report | Jamoliddin | `ops-report` | `Makefile`, `README.md`, `.gitignore`, `report.pdf` |
| 6 | Testing and load | Bulat | `testing` | `tests/*.sh` |

The table in `README.md` and section 6 of the report must match this table (Details 2 §5).

## What each owner delivers

1. **Islam: protocol, client and server.**
   - The message format between the programs (names, fields, error replies) and the send and receive functions everyone uses (`send_line`, `recv_line`, `recv_bytes`). How the reply to `fetch` ends. All of this is in `docs/protocol.md`.
   - The `client` program.
   - The server (`src/server.c`, design in `docs/server.md`): threads, `accept` and 8+ clients at once, worker sessions, counting free slots, the dispatcher (**when** a job is sent), waiting for the `cancel` confirmation, `SIGTERM`.
2. **Amir: policy.** The function `sched_next()` in `src/scheduler.c` decides **which** queued job runs next (contract: `docs/server.md` §3.2). FIFO first, then a second policy (priority with aging). A trace of a real run that proves the policy works.
3. **Mirakbar: worker.** `fork`, `exec`, a pipe for the output, the timeout (kill the whole process group), why a job died (`KILLED TIMEOUT` / `CANCELLED` / `KILLED SIGNAL n`), no zombie processes, a clean exit on `SIGTERM`.
4. **Abdulloh: durability.** The job table and job states (`src/jobs.c`, contract with the server: `docs/server.md` §3.1), one function `jobs_set_state()` for every state change, job output in `out/`. Part 2: the journal `jobs.log` through the given `journal.h`, and rebuilding the table at restart.
5. **Jamoliddin: build and report.** The `Makefile` (`make` builds everything on a clean Ubuntu), order in the repository, `report.pdf` (at most 4 pages, 6 sections).
6. **Bulat: tests.** A script for "8 clients at once", a script that runs rows 1–13 by itself, checks for zombie processes and file descriptor leaks.

## Repository layout

```
README.md                     project overview: team, owners, build, contract
OWNERS.md                     this file (the team leader edits the owners table)
CONTRIBUTING.md               branches, commits, pull requests, git cheat sheet
SCHEDULE.md                   deadlines
CODE_OF_CONDUCT.md            how the team works together, academic integrity
SECURITY.md                   where it is safe to run the server, how to report a problem
LICENSE                       MIT
Details_1.pdf, Details_2.pdf  the course assignment
Makefile                      Jamoliddin
.gitignore                    Jamoliddin
.gitmessage                   commit message template
.github/
  pull_request_template.md    pull request template
  ISSUE_TEMPLATE/             issue templates: task, bug
docs/
  protocol.md                 Islam
  server.md                   Islam (server design and the contract with jobs.h / scheduler.h)
src/
  net.h                       given by the course, DO NOT CHANGE
  journal.h                   given by the course, DO NOT CHANGE
  protocol.h / protocol.c     Islam
  client.c                    Islam
  server.h / server.c         Islam
  scheduler.h / scheduler.c   Amir
  jobs.h / jobs.c             Abdulloh
  worker.c                    Mirakbar
tests/                        Bulat
report/report.md              Jamoliddin (the report draft; exported to report.pdf)
report.pdf                    Jamoliddin (at the end)
```

**Not** in the repository: `server`, `worker`, `client` (the built programs), `jobs.log`, `out/`. `.gitignore` keeps them out.
