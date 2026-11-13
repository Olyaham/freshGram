# 06 — Validation, sanitizers and runtime coverage

Статус: **PARTIAL PASS; FULL VALIDATION OPEN.** Повторены разрешённые
standalone/synthetic tests и PFS unit tests. Приложение и plugin-host target не
собирались. Валидация реального legacy-профиля, платформенные UI/runtime tests,
полный fuzzing и часть fault matrix остаются открытыми.

## Ref и ограничения выполнения

- Upstream: `9b41d8603661b483760d9dc6b9bd3cc92ffec870`.
- Downstream: `92195243547322063b344e12fccbb51d7a568a7e`.
- Оба repository `AGENTS.md` требуют избегать сборки приложения. Запускались
  standalone test harnesses и узкие компиляции их source files; `Telegram`,
  полный `plugins_host` target и cross-platform client targets не собирались.
- Использовались только synthetic fixtures и временные каталоги. Production
  `tdata`, ключи и профили не открывались.

## Выполненные проверки

| Команда/проверка | Результат |
|---|---|
| `./tools/vfs-tests/run.sh` | **PASS, exit 0**: encrypted VFS regressions, crypto fault injection, corrupt/truncated pages, journal/crash replay и simulated ENOSPC. Старый VFS zero-page negative control также выполнился. `evidence/task06-vfs-tests.log` |
| Существующий VFS ASan/UBSan run | **PASS, exit 0** без sanitizer reports. `evidence/vfs-tests-asan.log` |
| `./tools/plugin-tests/run.sh` | **PASS, exit 0**: permission checks, queue limits, IPC framing и SQLite recovery/privacy. `evidence/task06-plugin-tests.log` |
| Существующий SQLite/queue ASan/UBSan | **PASS**, `DATABASE TESTS: OK`, `QUEUE RESULT: 0`; sanitizer reports отсутствуют. `evidence/plugin-database-asan.log`, `evidence/plugin-queue-asan.log` |
| Существующий Broker TSan stress | **PASS, exit 0**, 32 SocketWorker self-destruction iterations; TSan report отсутствует. `evidence/plugin-broker-tsan.log` |
| `secret_rekey_test.cpp` standalone | **PASS, exit 0**: 25 checks, 0 failures; concurrent exchange arbitration, trigger thresholds, stale exchange cleanup и layer gating. `evidence/task06-secret-rekey.log` |
| `secret_protocol_test.cpp` standalone | **PASS, exit 0**: 29 checks, 0 failures; RequestKey/AcceptKey/CommitKey/AbortKey wire encoding, round trip и truncated inputs. Скомпилирован с временным `FreshStorage::CurrentPath` stub в `/tmp/opencode`; OpenSSL 3 сообщает deprecated AES-IGE warnings. `evidence/task06-secret-protocol.log` |
| `python3 tools/fixtures/freshgram_fixtures.py verify` | **PASS, exit 0**: 11 files, 25 canonical rows. `evidence/task06-fixture-verify.log` |
| `tools/fixtures/run_crosscheck.sh` | **PASS, exit 0**: AES-IGE/OpenSSL vectors и AYV1/AYV2/FGV1/FGV2 synthetic cross-check. `evidence/task06-crypto-crosscheck.log` |
| Migration reproducer под ASan/UBSan | **PASS без sanitizer report, exit 0**; reproducer намеренно показывает opaque ciphertext copy, а не принятую миграцию. `evidence/task06-migration-asan.log` |
| Backup basename/AAD probe | **EXPECTED FAILURE REPRODUCED, harness exit 0**: старый basename аутентифицируется, переименованный — `InvalidTag`. `evidence/task06-backup-context.log` |
| Linux Landlock/seccomp/rlimit sandbox | **PASS, exit 0**. `evidence/plugin-linux-sandbox-tests.log` |
| `git diff --check` | **PASS** в upstream working tree на последней проверке. |

## Не пройдено / блокеры

- `Telegram/plugins_host/tests/test_manager.cpp`, `test_install.cpp` и
  `test_manifest.cpp` не компилируются: отсутствует `wasmtime.hh`. Это
  блокирует manager-level permission update, lifecycle/shutdown TSan и полный
  plugin-host suite. `evidence/plugin-manager-test-compile-task03.log` и
  `evidence/plugin-host-test-compile.log`.
- Windows AppContainer и macOS sandbox не запускались в Linux environment.
- No integrated fuzz campaign для manifest, IPC, encrypted SQLite pages или
  migration parser; no long-running TSan on manager cancel/shutdown.
- Не инжектированы все crash/restart boundaries миграции, write/rename failures
  для `initialize()`, backup restore и downgrade. Отдельный synthetic
  `FreshMigrationV4::Run()` probe доказывает только текущую opaque copy.
- Translator consent UI, tiling, screenshot pixels, search/history, secret-chat
  end-to-end state machine, lock/unlock и password-change сценарии не запускались
  в приложении.
- Полное сравнение Telegram Desktop 7.3.1→7.6 core API/TL schema/MTProto и
  submodule pins из downstream rebase не валидировалось отдельной сборкой (**OPEN**).
- Нет измерений startup/memory/I/O на representative real profile; real-profile
  тест не проводился и не заменяется synthetic DB.

## Debug build — запрошенная проверка текущего артефакта

- Найден `upstream/out/Debug/freshGram`, ELF x86-64 с debug info, размер
  4,615,899,648 bytes, SHA-256
  `5fb1f52a9bef762388514a4dda4de472ebe88e5ce02aea354af64a766e5d0a35`. В
  `out/.ninja_log` имеется successful link record для `Debug/freshGram`;
  сохранённого лога старой команды с exit status нет, поэтому исторический
  линк подтверждается только артефактом и записью Ninja. Данные: `evidence/task06-debug-artifact.txt`.
- Время артефакта — 2026-11-11 23:41:22 +0300, раньше изменения
  `ayu_database.cpp` (2026-11-12 00:00:41 +0300). Артефакт не содержит task 04
  правку и не подтверждает Debug-сборку текущих изменений.
- Повторный `ninja -C out -n Telegram` завершился с code 1: build tree требует
  `/usr/src/tdesktop`, сообщает `Permission denied` и отсутствующий
  `export_api_wrap.cpp`. Полный dry-run сохранён в
  `evidence/task06-debug-ninja-dry-run.log`. Приложение не пересобиралось согласно
  обоим `AGENTS.md`; Debug build **current changes — NOT VERIFIED**.

## Вывод

Узкие VFS, plugin storage/queue и PFS wire/decision regressions, перечисленные в
таблице, проходят. Это не закрывает acceptance: app-level migration, manager
lifetime, cross-platform sandbox и реальные UI/protocol сценарии остаются OPEN.
При незакрытой миграции FG-P0-001 общий результат validation — **NO-GO**.
