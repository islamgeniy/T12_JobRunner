# Протокол

Полный контракт — `docs/protocol.md` в репозитории (владелец: Islam). Эта страница — краткое
содержание со ссылками в код.

## Разбиение на сообщения

- Каждое сообщение — **одна строка текста, оканчивающаяся на `\n`**; слова разделены одним
  пробелом. Отправляется через [[send_line]], принимается через [[recv_line]] (по байту, поэтому
  никогда не залезает в следующее сообщение).
- Команда задачи — всегда **последнее поле** и занимает весь остаток строки, поэтому в ней могут
  быть пробелы. Разрезается через [[cut_word]].
- Бинарный вывод задачи передаётся как **длина** в строке (`OK <nbytes>`,
  `REPORT <id> <nbytes> …`), а за ней ровно столько сырых байт ([[send_all]], [[recv_bytes]]).
- Лимиты: строка ≤ [[MAX_LINE]], команда ≤ [[MAX_CMD]], вывод ≤ [[MAX_OUTPUT]].
- Все три программы игнорируют `SIGPIPE` ([[ignore_sigpipe]]), поэтому запись в закрытый сокет
  возвращает ошибку, а не убивает процесс.

## Клиент ↔ сервер: один запрос, один ответ

| Запрос | Ответы | Обрабатывает |
|---|---|---|
| `SUBMIT <timeout> <prio> <cmd>` | `OK T12-7` · `ERR bad timeout` · `ERR bad priority` · `ERR command too long` · `ERR journal` | [[do_submit]] |
| `STATUS <id>` | `OK T12-7 <состояние>` · `UNKNOWN T12-7 UNKNOWN` | [[do_status]] |
| `CANCEL <id>` | `OK T12-7 CANCELLED` · `NO T12-7 ALREADY FINISHED` · `UNKNOWN …` · `ERR journal` | [[do_cancel]] |
| `FETCH <id>` | `OK <nbytes>` + байты · `NO T12-7 NOT FINISHED` · `UNKNOWN …` | [[do_fetch]] |
| что-то другое | `ERR bad request` | [[handle_client_request]] |

Первое слово определяет код выхода клиента; остаток печатается как есть ([[show_reply]]):
`OK` → 0, `NO` → 1, `UNKNOWN` → 2, `ERR` → 4, проблемы соединения → 3 ([[EXIT_*]]).

## Воркер ↔ сервер: одно долгое соединение

| Направление | Сообщение | Кто отправляет | Кто обрабатывает |
|---|---|---|---|
| W → S | `HELLO <K>` | [[worker.c:main]] | [[connection_thread]] → [[run_worker_session]] |
| S → W | `RUN <id> <timeout> <cmd>` | [[dispatch]] | [[handle_server_message]] → [[start_job]] |
| S → W | `CANCEL <id>` | [[cancel_running_job]] | [[worker.c:cancel_job]] |
| W → S | `REPORT <id> <nbytes> <state>` + байты | [[worker.c:finish_job]] | [[do_report]] |
| W → S | `BYE` | [[shut_down]] | [[serve_worker]] |

`nbytes` идёт **до** состояния, потому что в состоянии от одного до трёх слов
(`DONE 0`, `KILLED TIMEOUT`, `KILLED SIGNAL 9`). Воркер не отвечает на `RUN`: задача считается
`RUNNING` с момента, когда сервер её отправил.

## Журнал `jobs.log`

| Строка | Кто пишет | Когда |
|---|---|---|
| `SUBMIT <id> <timeout> <prio> <cmd>` | [[jobs_submit]] | до того, как клиент получит `OK <id>` |
| `STATE <id> <state>` | [[jobs_set_state]] | до любого ответа и до отправки `RUN` |

Читается обратно при старте в [[jobs_init]] через [[apply]].

## Шесть текстов состояний

Один и тот же текст используется в протоколе, в журнале и в выводе `client status` — его пишет
одна функция ([[state_to_text]]) и разбирает одна ([[jobs_parse_state]]):

`QUEUED` · `RUNNING` · `DONE <code>` · `KILLED TIMEOUT` · `KILLED SIGNAL <n>` · `CANCELLED`
