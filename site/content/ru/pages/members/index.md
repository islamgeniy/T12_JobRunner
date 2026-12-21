# Команда 12

**Владелец** компонента объясняет его на ярмарке и меняет его код вживую. Читать и предлагать может
любой; файлы другого владельца меняются только после согласования с ним.

| # | Участник | Компонент | Код |
|---|---|---|---|
| 1 | [Islam](islam.md) (тимлид) | Протокол, клиент и сервер | [Протокол](../code/protocol.md) · [Клиент](../code/client.md) · [Сервер](../code/server.md) |
| 2 | [Amir](amir.md) | Планировщик и политика | [Планировщик](../code/scheduler.md) |
| 3 | [Mirakbar](mirakbar.md) | Воркер и лимиты | [Воркер](../code/worker.md) |
| 4 | [Abdulloh](abdulloh.md) | Надёжность и восстановление | [Таблица задач и журнал](../code/jobs.md) |
| 5 | [Jamoliddin](jamoliddin.md) | Сборка и отчёт | [Сборка](../code/build.md) |
| 6 | [Bulat](bulat.md) | Тестирование и нагрузка | [Тесты](../code/tests.md) |

## Как компоненты зависят друг от друга

```mermaid
flowchart LR
  I["Islam<br>протокол · клиент · сервер"]
  A["Amir<br>планировщик"]
  M["Mirakbar<br>воркер"]
  B["Abdulloh<br>jobs + журнал"]
  J["Jamoliddin<br>Makefile"]
  T["Bulat<br>тесты"]
  I -- "вызывает sched_next()" --> A
  A -- "читает jobs_at()" --> B
  I -- "вызывает jobs_* ()" --> B
  M -- "использует send_line() …" --> I
  I -- "RUN / CANCEL ⇄ REPORT" --- M
  J -- "собирает" --> I & A & M & B
  T -- "тестирует всю систему" --> I & M & B
```

Два контракта внутри процесса записаны в `docs/server.md` §3: `scheduler.h` (Amir ↔ Islam) и
`jobs.h` (Abdulloh ↔ Islam). Сетевой контракт между программами — `docs/protocol.md`.
