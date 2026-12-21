# Жизнь задачи

Одна задача, `echo hello` с таймаутом 10 с, от `submit` до `fetch`. Каждый шаг ссылается на код,
который его выполняет.

## Последовательность

```mermaid
sequenceDiagram
  autonumber
  participant C as client
  participant CT as server: поток соединения
  participant J as jobs.c + jobs.log
  participant D as server: диспетчер
  participant WT as server: поток воркера
  participant W as worker
  participant P as задача (sh -c)

  C->>CT: SUBMIT 10 0 echo hello
  CT->>J: jobs_submit() → журнал "SUBMIT T12-1 10 0 echo hello" (fsync)
  CT-->>D: broadcast table_changed
  CT->>C: OK T12-1
  D->>J: sched_next() выбирает T12-1
  D->>J: jobs_set_state(RUNNING) → журнал "STATE T12-1 RUNNING"
  D->>W: RUN T12-1 10 echo hello
  W->>P: fork · setpgid · dup2(pipe) · exec /bin/sh -c
  P-->>W: "hello\n" через pipe, затем exit 0
  W->>W: SIGCHLD → self-pipe → waitpid · EOF pipe
  W->>WT: REPORT T12-1 6 DONE 0 + "hello\n"
  WT->>J: jobs_save_output() → out/T12-1 (fsync, rename)
  WT->>J: jobs_set_state(DONE 0) → журнал "STATE T12-1 DONE 0"
  WT-->>D: broadcast table_changed (слот свободен)
  C->>CT: FETCH T12-1  (новое соединение)
  CT->>J: jobs_load_output()
  CT->>C: OK 6 + "hello\n"
```

## Шаг за шагом

| # | Что происходит | Код |
|---|---|---|
| 1 | Клиент проверяет аргументы и собирает строку | [[build_submit]], [[send_line]] |
| 2 | Главный поток сервера принимает соединение и запускает поток | [[accept_forever]], [[connection_thread]] |
| 3 | Первая строка не `HELLO`, значит, это запрос клиента | [[handle_client_request]], [[do_submit]] |
| 4 | Задача записывается в журнал **до** того, как появится в таблице | [[server.c:add_job]], [[jobs_submit]], [[journal_append]], [[apply]] |
| 5 | Только теперь отправляется id | [[do_submit]] |
| 6 | Диспетчер просыпается, находит свободного воркера и спрашивает политику | [[dispatcher_thread]], [[least_busy_free_worker]], [[sched_next]] |
| 7 | `RUNNING` пишется в журнал, затем отправляется `RUN` | [[dispatch]], [[jobs_set_state]], [[send_to_worker]] |
| 8 | Воркер запускает задачу через `fork` в своей группе процессов | [[handle_server_message]], [[start_job]], [[child_exec]] |
| 9 | Вывод читается по мере поступления, таймаут отслеживается | [[read_output]], [[check_timeouts]], [[poll_timeout]] |
| 10 | Процесс завершается, `SIGCHLD` будит цикл, процесс собирается | [[on_sigchld]], [[wake_main_loop]], [[reap_children]], [[on_reaped]] |
| 11 | Собран **и** pipe на EOF → `REPORT` | [[report_finished]], [[state_text]], [[worker.c:finish_job]] |
| 12 | Сервер сохраняет вывод **до** записи `DONE` в журнал | [[do_report]], [[read_report]], [[jobs_save_output]], [[server.c:finish_job]] |
| 13 | `STATUS` / `FETCH` читают таблицу и файл | [[do_status]], [[do_fetch]], [[jobs_load_output]] |
| 14 | Клиент печатает байты и выходит с кодом 0 | [[show_reply]], [[copy_output]] |

## Состояния задачи

```mermaid
stateDiagram-v2
  [*] --> QUEUED: SUBMIT (журнал SUBMIT)
  QUEUED --> RUNNING: dispatch()
  QUEUED --> CANCELLED: CANCEL в очереди
  RUNNING --> QUEUED: воркер потерян / перезапуск сервера
  RUNNING --> DONE: завершилась (code = статус выхода)
  RUNNING --> KILLED_TIMEOUT: воркер убил её по сроку
  RUNNING --> KILLED_SIGNAL: сигнал n (SIGTERM воркеру → 9)
  RUNNING --> CANCELLED: CANCEL во время выполнения
  DONE --> [*]
  KILLED_TIMEOUT --> [*]
  KILLED_SIGNAL --> [*]
  CANCELLED --> [*]
```

Стрелки — это ровно [[transition_ok]]. Каждая стрелка — один вызов [[jobs_set_state]] и одна
строка `STATE` в `jobs.log`; финальное состояние больше никогда не меняется, даже при
проигрывании журнала.

| Стрелка | Кто вызывает `jobs_set_state` |
|---|---|
| QUEUED → RUNNING | [[dispatch]] |
| QUEUED → CANCELLED | [[mark_cancelled]] из [[server.c:cancel_job]] |
| RUNNING → финальное | [[server.c:finish_job]] после `REPORT` |
| RUNNING → CANCELLED (нет отчёта за 5 с) | [[cancel_running_job]] |
| RUNNING → QUEUED / CANCELLED (воркер потерян) | [[release_jobs_of]] |
| RUNNING → QUEUED (перезапуск) | [[jobs_init]] |
