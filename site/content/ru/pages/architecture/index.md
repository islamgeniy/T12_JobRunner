# Как всё связано — обзор

## Три программы, один протокол

```mermaid
flowchart TB
  subgraph CLIENT["client (Islam)"]
    cl["client.c"]
  end
  subgraph SERVER["server"]
    sv["server.c<br>потоки, сокеты, диспетчер<br>(Islam)"]
    sc["scheduler.c<br>какая задача следующая<br>(Amir)"]
    jb["jobs.c<br>таблица задач + журнал<br>(Abdulloh)"]
    log[("jobs.log")]
    out[("out/T12-n")]
    sv -- "sched_next()" --> sc
    sc -- "jobs_at() / jobs_count()" --> jb
    sv -- "jobs_submit() / jobs_set_state()<br>jobs_find() …" --> jb
    jb -- "journal_append()" --> log
    jb -- "jobs_save_output()" --> out
  end
  subgraph WORKER["worker (Mirakbar)"]
    wk["worker.c<br>цикл poll()"]
    sh[["/bin/sh -c cmd<br>(своя группа процессов)"]]
    wk -- "fork + exec" --> sh
    sh -- "pipe: stdout + stderr" --> wk
  end
  cl -- "SUBMIT · STATUS · CANCEL · FETCH" --> sv
  sv -- "OK · NO · UNKNOWN · ERR" --> cl
  wk -- "HELLO K · REPORT · BYE" --> sv
  sv -- "RUN · CANCEL" --> wk
  P{{"protocol.c — send_line / recv_line / send_all / recv_bytes<br>(используют все три программы)"}}
  P -.- cl
  P -.- sv
  P -.- wk
```

- **Клиент** живёт недолго: один запрос, один ответ, выход ([[client.c:main]]).
- **Воркер** держит одно долгое соединение с сервером и выполняет до `K` задач одновременно
  ([[worker.c:main]]).
- **Сервер** — единственная программа, которая знает все задачи. Внутри него три компонента трёх
  людей встречаются через два маленьких контракта: `scheduler.h` (одна функция, [[sched_next]]) и
  `jobs.h` (API таблицы, см. [Таблица задач и журнал](../code/jobs.md)).
- Каждое чтение и каждая запись в сеть идут через `protocol.c` ([[send_line]], [[recv_line]],
  [[send_all]], [[recv_bytes]]).

## Кто что решает

| Вопрос | Кто отвечает | Владелец |
|---|---|---|
| **Когда** отправить задачу? | [[dispatcher_thread]] — как только есть задача в очереди и свободный слот | Islam |
| **Какую** задачу отправить? | [[sched_next]] — приоритет со старением | Amir |
| **Где** она выполнится? | [[least_busy_free_worker]] — наименее занятый воркер со свободным слотом | Islam |
| **Как** она выполняется? | [[start_job]] + [[child_exec]] — `fork`, своя группа, pipe, `exec` | Mirakbar |
| **Чем она закончилась?** | [[state_text]] — код выхода, таймаут, отмена или сигнал | Mirakbar |
| **Сохранена ли на диске?** | [[jobs_set_state]] — сначала журнал, потом таблица | Abdulloh |
| **Всё ли работает?** | [[run_all.sh:header|tests/run_all.sh]] — 13 строк | Bulat |
| **Собирается ли?** | [[Makefile:all|make]] | Jamoliddin |

## Три правила, на которых держится устройство

1. **Сначала журнал, ответ последним.** Ни одному клиенту не сообщают об изменении, пока оно не
   записано в `jobs.log` с `fsync` ([[jobs_submit]], [[jobs_set_state]], [[journal_append]]).
   Поэтому `kill -9` серверу не теряет ни одной принятой задачи.
2. **Один замок на все общие данные сервера, и он никогда не держится во время разговора с
   клиентом.** [[table_lock]] защищает таблицу задач, массив [[workers]] и каждую запись в сокет
   воркера. См. [Потоки и блокировки сервера](threads.md).
3. **В каждый сокет в каждый момент пишет только один поток.** На сервере это гарантирует замок
   ([[send_to_worker]]), в воркере — то, что поток всего один ([[worker.c:main]]). Поэтому
   `REPORT` (строка плюс сырые байты) никогда не смешивается с другим сообщением.

## Куда дальше

- [Жизнь задачи](lifecycle.md) — одна задача от `submit` до `fetch`, функция за функцией.
- [Потоки и блокировки сервера](threads.md) — кто кого ждёт.
- [Сценарии сбоев](scenarios.md) — отмена, таймаут, смерть воркера, `kill -9` серверу.
- [Протокол](protocol.md) — каждое сообщение в сети.
- [Граф вызовов](callgraph.md) — каждый вызов через границу модуля, построенный по коду.
