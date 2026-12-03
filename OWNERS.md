# Кто за что отвечает

Владелец (owner) — человек, который на защите объясняет свой компонент и меняет его код вживую. Смотреть и предлагать правки может любой, но **чужие файлы меняем только после договорённости с владельцем**.

| # | Component | Owner | Ветка | Файлы |
|---|-----------|-------|-------|-------|
| 1 | Protocol, client and server | Islam | `protocol-client` | `src/protocol.h`, `src/protocol.c`, `src/client.c`, `src/server.h`, `src/server.c`, `docs/protocol.md`, `docs/server.md` |
| 2 | Scheduler and policy | Amir | `scheduler` | `src/scheduler.h`, `src/scheduler.c` |
| 3 | Worker and limits | Mirakbar | `worker` | `src/worker.c` |
| 4 | Durability and recovery | Abdulloh | `durability` | `src/jobs.h`, `src/jobs.c` |
| 5 | Operations and report | Jamoliddin | `ops-report` | `Makefile`, `README.md`, `.gitignore`, `report.pdf` |
| 6 | Testing and load | Bulat | `testing` | `tests/*.sh` |

Таблица в `README.md` и раздел 6 отчёта должны совпадать с этой таблицей (Details 2 §5).

## Что именно делает каждый

1. **Islam — протокол, клиент и сервер.**
   - Формат сообщений между программами (названия, поля, ответы с ошибками) и функции отправки и чтения (`send_line`, `recv_line`, `recv_bytes`), которыми пользуются все. Как заканчивается ответ на `fetch`. Всё это — `docs/protocol.md`.
   - Программа `client`.
   - Сервер (`src/server.c`, устройство — `docs/server.md`): потоки, `accept` и 8+ клиентов одновременно, сессии worker, учёт свободных слотов, диспетчер (**когда** отдать задачу), ожидание подтверждения `cancel`, `SIGTERM`.
2. **Amir — политика.** Функция `sched_next()` в `src/scheduler.c` решает, **какая** задача из очереди идёт следующей (договор — `docs/server.md` §3.2). Сначала FIFO, потом вторая политика (например, priority with aging). Trace реального запуска, который доказывает, что политика работает.
3. **Mirakbar — worker.** `fork`, `exec`, pipe для вывода, таймаут (убить всю группу процессов), причина смерти задачи (`KILLED TIMEOUT` / `CANCELLED` / `KILLED SIGNAL n`), отсутствие zombie-процессов, корректный выход по `SIGTERM`.
4. **Abdulloh — надёжность.** Таблица задач и их состояния (`src/jobs.c`, договор с сервером — `docs/server.md` §3.1), одна функция `jobs_set_state()` для любой смены состояния, вывод задач в `out/`. Part 2: журнал `jobs.log` через данный `journal.h` и восстановление таблицы при рестарте.
5. **Jamoliddin — сборка и отчёт.** `Makefile` (`make` собирает всё на чистой Ubuntu), порядок в репозитории, `report.pdf` (до 4 страниц, 6 разделов).
6. **Bulat — тесты.** Скрипт «8 клиентов одновременно», скрипт, который сам прогоняет ряды 1–13, проверки на zombie-процессы и утечки file descriptors.

## Структура репозитория

```
README.md                     обзор проекта (EN): команда, владельцы, сборка, контракт
OWNERS.md                     этот файл (лидер правит таблицу владельцев)
CONTRIBUTING.md               ветки, коммиты, PR, шпаргалка git
SCHEDULE.md                   сроки
CODE_OF_CONDUCT.md            правила работы команды, академическая честность
SECURITY.md                   где безопасно запускать сервер, как сообщить о проблеме
Makefile                      Jamoliddin
.gitignore                    Jamoliddin
.gitmessage                   шаблон сообщения коммита
.github/
  pull_request_template.md    шаблон Pull Request
  ISSUE_TEMPLATE/             шаблоны issues: задача, ошибка
docs/
  protocol.md                 Islam
  server.md                   Islam (устройство сервера и договор с jobs.h / scheduler.h)
src/
  net.h                       дан преподавателем, НЕ МЕНЯТЬ
  journal.h                   дан преподавателем, НЕ МЕНЯТЬ
  protocol.h / protocol.c     Islam
  client.c                    Islam
  server.h / server.c         Islam
  scheduler.h / scheduler.c   Amir
  jobs.h / jobs.c             Abdulloh
  worker.c                    Mirakbar
tests/                        Bulat
report.pdf                    Jamoliddin (в конце)
```

В репозиторий **не попадают**: `server`, `worker`, `client` (собранные программы), `jobs.log`, `out/`. Это прописано в `.gitignore`.
