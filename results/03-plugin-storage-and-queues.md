# 03 — Plugin SQLite recovery, storage privacy, queues and lifetime

Статус: **FIX IMPLEMENTED; ACCEPTANCE PARTLY OPEN.** Recovery, queue invariants,
plaintext policy и standalone проверки реализованы. Manager shutdown под TSan,
UI runtime и sandbox-проверки других ОС остаются открытыми.

База: `Snowy-Fluffy/freshGram@9b41d8603661b483760d9dc6b9bd3cc92ffec870`.
Рабочее дерево: `~/freshgram-audit-20261110/upstream`; `~/freshGram` не затронут.
Использовались только синтетические значения и временные каталоги.

## FG-P2-006 — SQLite recovery sidecars

- **Threat model:** при повреждённом `store.sqlite` ошибка rename или частичный
  I/O сбой не должны уничтожать WAL с уже закоммиченными данными либо позволять
  повторно подключить orphan WAL к новой пустой БД.
- **Baseline:** `plugins_host/src/fgpl/database.cpp` удалял `-wal` и `-shm`, даже
  если rename основной БД в `.corrupt` завершился ошибкой.
- **Изменение:** `database_recovery.h` сначала проверяет отсутствие целевого
  `.corrupt`, затем перемещает основную БД, `-wal` и `-shm` в единый набор
  `.corrupt`, `.corrupt-wal`, `.corrupt-shm`. Ошибка любой операции прекращает
  recovery. Перед SQLite open orphan sidecar без main-файла приводит к отказу,
  а не к попытке открыть/создать БД с чужим WAL.
- **Regression tests:** `test_database.cpp::TestRenameFailurePreservesWal`
  инжектирует отказ rename и проверяет побайтное сохранение main/WAL/SHM;
  `TestQuarantineMovesRecoverySet` проверяет успешное перемещение полного набора;
  `TestPartialQuarantineBlocksOrphanSidecars` проверяет fail-closed после
  частичного перемещения.
- **Ограничение:** инъекция проверяет состояние файлов при ошибках операций,
  но не эмулирует power loss или реальную неисправность файловой системы.

## FG-P2-007 — Privacy policy для `storage.sql`

- **Threat model:** копия каталога профиля или offline disclosure раскрывает
  значения, записанные плагином в собственной SQL-БД. Защита от malware с теми
  же правами пользователя не заявляется.
- **Baseline:** `manager.cpp` создаёт обычный `data/store.sqlite`; этот путь не
  использует FreshGram VFS, key derivation или encrypted container.
- **Изменение:** описание разрешения `storage.sql` дополнено предупреждением:
  SQLite-файл не шифруется FreshGram и не подходит для хранения секретов.
- **Regression test:** `test_database.cpp::TestSqliteDataIsPlaintextAtRest`
  записывает синтетический canary и находит его в `store.sqlite` либо `-wal`.
  Шифрование не добавлялось — отдельный ключевой lifecycle и миграция требуют
  отдельного дизайна.

## FG-P3-009 — Queue byte-budget invariant

- **Threat model:** слишком большое одиночное событие, нулевой предел или
  арифметическое переполнение не должны обходить лимиты памяти очереди.
- **Изменение:** `event_queue.h::TryEnqueueEvent` отклоняет oversized события и
  нулевые пределы до eviction; проверяет байты через subtraction-safe условие;
  общий helper используется всеми шестью местами добавления событий в
  `manager.cpp`, включая translate/AI/transcribe.
- **Regression coverage:** `tools/plugin-tests/queue_test.cpp` проверяет
  oversized event, нулевые limits, eviction, сохранение обоих budgets и
  `size_t`-переполнение. `test_manager.cpp::TestQueueByteBudgetRejectsOversized`
  добавлен как manager integration test, но не исполнен из-за отсутствующего
  Wasmtime header.

## FG-I-010 — SocketWorker lifetime

- **Аудит:** worker loop владеет `State` через `shared_ptr`; `run()` удерживает
  stack-local ожидание до завершения posted closure; manager хранит `Broker` в
  shared ownership и join-ит instance thread до уничтожения instance. При этом
  `releaseSockets()` использует borrowed `SocketWorker*` после unlock, а self-
  destruction вызывает detach — эти пути требуют проверки shutdown-порядка.
- **Regression stress:** `test_broker.cpp::TestSocketWorkerSelfDestruction`
  32 раза снимает последний внешний `Broker` owner из awaited socket task и
  ждёт закрытия сокета. Полный standalone `test_broker` выполнен с TSan: гонок,
  UAF и sanitizer reports не найдено.
- **Статус:** подтверждённой гонки нет. Manager-level stop/cancel/shutdown
  сценарии под TSan остаются **OPEN**: `test_manager.cpp` не компилируется без
  `wasmtime.hh`.

## SQL quota, IPC и sandbox

- Существующий SQLite quota/timeout покрывается
  `test_database.cpp::TestQuotaAndTimeout`; тест входит в standalone runner и
  прошёл ASan/UBSan.
- Новый durable smoke harness `tools/plugin-tests/ipc_test.cpp` проверяет
  framed CBOR round-trip, oversized write/read, malformed CBOR и truncated
  frame. IPC implementation не менялась.
- Linux `test_sandbox` (`Landlock`, seccomp и rlimits) собран из существующего
  теста и прошёл. Sandbox не ослаблялся и не удалялся.
- Windows AppContainer и macOS sandbox в Linux-среде не запускались: **OPEN**.

## Mobile reference check

Обычный Nagram и Nagram XF не содержат соответствующей desktop plugin-host,
SQLite или WASM модели. В Extraless найдена отдельная Android Python plugin
модель: настройки разделены по plugin в `SharedPreferences`, а permissions
проверяются у action sinks; plugin SQL/WASM host отсутствует. Код не переносился.

## Проверки

| Проверка | Результат |
|---|---|
| `./tools/plugin-tests/run.sh` | **PASS**: permission harness, 4 queue checks, IPC framing checks и весь `test_database` (`DATABASE TESTS: OK`); `evidence/plugin-storage-queue-tests.log` |
| `test_database` с ASan/UBSan + SQLite amalgamation | **PASS**, без sanitizer report; `evidence/plugin-database-asan.log` |
| Queue harness с ASan/UBSan | **PASS**, без sanitizer report; `evidence/plugin-queue-asan.log` |
| Standalone `test_broker` с TSan, включая 32 self-destruction iterations | **PASS**, exit 0, без TSan report; `evidence/plugin-broker-tsan.log` |
| Linux sandbox test | **PASS**; `evidence/plugin-linux-sandbox-tests.log` |
| `-fsyntax-only`: `database.cpp`, `manager.cpp`, `dev_runner.cpp`, `test_broker.cpp`; `git diff --check` | **PASS** |
| `test_manager.cpp` syntax/manager integration tests | **BLOCKED**: `tests/wat_module.h:5: fatal error: wasmtime.hh: No such file or directory`; `evidence/plugin-manager-test-compile-task03.log` |
| Windows/macOS sandbox, manager shutdown TSan, UI runtime/app build | **OPEN**; полный app build не запускался согласно `upstream/AGENTS.md` |

## Изменённые файлы задачи

- `Telegram/plugins_host/src/fgpl/database.cpp`, новый `database_recovery.h` —
  recovery quarantine и fail-closed обработка orphan sidecars.
- `Telegram/plugins_host/src/fgpl/manager.cpp`, `manager.h`, новый
  `event_queue.h` — единая admission policy для всех event queue entry points.
- `Telegram/plugins_host/tests/test_database.cpp`, `test_manager.cpp`,
  `test_broker.cpp` — synthetic recovery/privacy, manager budget regression и
  SocketWorker self-destruction stress.
- `Telegram/SourceFiles/ayu/features/plugins/plugins_ui.cpp` и
  `Telegram/Resources/langs/lang.strings` — plaintext-at-rest notice около
  `storage.sql` consent.
- `tools/plugin-tests/run.sh`, `queue_test.cpp`, `ipc_test.cpp` — воспроизводимые
  standalone queue, IPC и SQLite проверки.
