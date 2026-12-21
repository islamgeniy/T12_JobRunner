---
hide:
  - navigation
---

# T12 JobRunner — the code, explained

A small **distributed job runner** in C for Linux, written by Team 12 for SOC 3010 Operating
Systems (Inha University in Tashkent, Fall 2026). A *job* is a shell command that someone wants to
run on another computer.

```mermaid
flowchart LR
  U([user]) -- "./client … submit 'sort big.txt' 10" --> CL[client]
  CL -- "SUBMIT 10 0 sort big.txt" --> SV[(server<br>job table + jobs.log)]
  SV -- "RUN T12-7 10 sort big.txt" --> WK[worker]
  WK -- "fork + exec /bin/sh -c" --> JOB[[job]]
  JOB -- "stdout + stderr (pipe)" --> WK
  WK -- "REPORT T12-7 … DONE 0 + output" --> SV
```

This site explains **every file, every function and every global variable** of the project,
each one next to its exact code. The code is taken automatically from the submitted commit
<!-- gen:pin -->, so line numbers and links always match GitHub.

<div class="grid cards" markdown>

- :material-transit-connection-variant: **[How it connects](architecture/index.md)**

    The three programs, the threads of the server, the life of one job and what happens when
    things fail — with diagrams.

- :material-account-group: **[Team](members/index.md)**

    Six members, six components. Each page lists everything that member owns, one line per
    symbol.

- :material-code-braces: **[Code](code/server.md)**

    One page per module. Every function, macro, type and global: its code, what it does, why,
    what it calls and who calls it.

- :material-magnify: **[Symbol index](reference/index.md)**

    All symbols A–Z. Or press ++s++ or ++slash++ to search.

</div>

## How to read a symbol card

Every card has the same parts:

1. **Name and kind** — `function · static` means only that file can call it.
2. **The code**, with the real line numbers; the grey link above it opens the same lines on GitHub.
3. **Explanation** — what it does, why it is written this way, and the operating-system idea
   behind it (pipes, signals, locks…).
4. **Calls / Called by / Uses / Used by** — links to other cards. Follow them to see how the
   pieces connect, across files and across team members.

## The programs

| Program | Built from | Owner(s) |
|---|---|---|
| `server` | `server.c`, `scheduler.c`, `jobs.c`, `protocol.c` | Islam, Amir, Abdulloh |
| `worker` | `worker.c`, `protocol.c` | Mirakbar, Islam |
| `client` | `client.c`, `protocol.c` | Islam |

Build with `make`, test with `bash tests/run_all.sh` (Jamoliddin, Bulat).
