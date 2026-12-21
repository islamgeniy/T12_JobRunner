# Team 12

The **owner** of a component explains it at the fair and changes its code live. Anyone may read
and suggest; files of another owner change only after agreeing with that owner.

| # | Member | Component | Code |
|---|---|---|---|
| 1 | [Islam](islam.md) (team leader) | Protocol, client and server | [Protocol](../code/protocol.md) · [Client](../code/client.md) · [Server](../code/server.md) |
| 2 | [Amir](amir.md) | Scheduler and policy | [Scheduler](../code/scheduler.md) |
| 3 | [Mirakbar](mirakbar.md) | Worker and limits | [Worker](../code/worker.md) |
| 4 | [Abdulloh](abdulloh.md) | Durability and recovery | [Job table and journal](../code/jobs.md) |
| 5 | [Jamoliddin](jamoliddin.md) | Operations and report | [Build](../code/build.md) |
| 6 | [Bulat](bulat.md) | Testing and load | [Tests](../code/tests.md) |

## How the components depend on each other

```mermaid
flowchart LR
  I["Islam<br>protocol · client · server"]
  A["Amir<br>scheduler"]
  M["Mirakbar<br>worker"]
  B["Abdulloh<br>jobs + journal"]
  J["Jamoliddin<br>Makefile"]
  T["Bulat<br>tests"]
  I -- "calls sched_next()" --> A
  A -- "reads jobs_at()" --> B
  I -- "calls jobs_* ()" --> B
  M -- "uses send_line() …" --> I
  I -- "RUN / CANCEL ⇄ REPORT" --- M
  J -- "builds" --> I & A & M & B
  T -- "tests the whole system" --> I & M & B
```

The two in-process contracts are written down in `docs/server.md` §3: `scheduler.h` (Amir ↔ Islam)
and `jobs.h` (Abdulloh ↔ Islam). The network contract between the programs is `docs/protocol.md`.
