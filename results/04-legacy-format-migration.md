# 04 — Legacy encrypted profile migration

Статус: **OPEN — FG-P0-001 подтверждена; критерии миграции не выполнены.**
Добавлена узкая fail-closed правка для ошибок импорта, но полноценное чтение
старых контейнеров и row-envelope не реализовано. Данные для проверки были только
синтетическими; реальные `tdata`, ключи и профили не читались.

## Ref и область проверки

- Upstream: `Snowy-Fluffy/freshGram@9b41d8603661b483760d9dc6b9bd3cc92ffec870`.
- Downstream: `Olyaham/freshGram:downstream/telegram-7.3.1@92195243547322063b344e12fccbb51d7a568a7e`.
- Fixtures: `fixtures/synthetic-v3`; генератор и проверка —
  `tools/fixtures/freshgram_fixtures.py`.
- Мобильные ориентиры проверены до изменений: обычный Nagram не содержит
  соответствующей Ayu-миграции; Nagram XF использует отдельный staged import и
  Room schema migrations; Extraless импортирует SQLite-экспорт через merge.
  Их форматы не совместимы с desktop FGV/AyuVault, код не переносился.

## FG-P0-001 — несовместимый контейнер и row-envelope

**Статус:** подтверждено по коду; перенос encrypted row-values воспроизведён на
синтетической БД. Полный app-level restore не запускался.

**Threat model:** пользователь открывает downstream-профиль Olya с корректным
local key в upstream-клиенте. При несовпадающем контейнере, контексте backup или
схеме приложение не должно принять ciphertext за обычный текст, создать пустую
актуальную БД либо потерять возможность вернуться к исходным данным.

**Подтверждение:**

1. `FreshStorage::MigrateLegacyNames()` перемещает `ayudata.enc` в
   `freshdata.enc`; `importSnapshot()` затем вызывает
   `FreshVault::ReadFile(snapshotPath(), true)`. Upstream `FreshVault` читает
   только свой `AYV1`/`AYV2`, не FGV1/FGV2. Поэтому downstream `FGV1/FGV2`
   snapshot не открывается тем reader и превращается в `SQLITE_NOTADB`; простое
   переименование контейнер не конвертирует.
2. `FreshMigrationV4::Run()` копирует текстовые и BLOB-поля из широких таблиц
   напрямую в `DeletedMessageV2`/`EditedMessageV2`. `FreshLegacyCopy::Run()` для
   остальных таблиц использует пересечение колонок. Ни один из этих путей не
   выполняет downstream row-AAD decrypt перед schema mapping. Это затрагивает
   `ayu1:`/`ayu2:` TEXT, FGV1/FGV2 BLOB и поля других таблиц; секретные строки,
   чаты и материалы ключей также требуют отдельной проверки контекстов.
3. Downstream `AyuDatabaseBackup::BackupContext()` включает basename файла в
   FGV2 AAD. `MoveDataCopies()` заменяет префикс имени `ayudata_` на
   `freshdata_`. На синтетическом backup исходное имя проходит аутентификацию,
   преобразованное имя даёт `InvalidTag`.

**Threat/reproducer и regression coverage:**

- `tools/fixtures/run_migration_v4_probe.sh` компилирует и вызывает настоящий
  upstream `FreshMigrationV4::Run()` на синтетической schema-v3 SQLite. Вывод:
  `deleted=4 edited=3`; message 102 сохранил `ayu2:` и `FGV2`, message 103 —
  `ayu1:` и `FGV1`; `extraBytes=499` для message 102 показывает sealed rare
  fields в compact payload. Это прямой reproducer opaque-copy дефекта, не тест
  исправленного decrypt-пути.
- `tools/fixtures/backup_context_probe.py` воспроизводит AAD mismatch после
  basename rename.
- Regression test для успешного decrypt+semantic migration и проверки
  downgrade **pending**. Текущие reproducer-тесты не закрывают этот критерий.

## Импорт без потери исходника

В `ayu_database.cpp::prepareStorage()` удалён `importOrKeepAside()`. Раньше
не-`system_error` ошибка импорта могла переместить исходный файл в
`freshdata_import_failed_*`, вставить актуальный `SchemaVersion` и продолжить с
пустой БД. Теперь ошибка распространяется, исходник остаётся на месте, а
`SchemaVersion` из `copyAttached()` не фиксируется при rollback. Повторный старт
может повторить импорт вместо того, чтобы считать пустую БД мигрированной.

Это частичная защита. Regression test поведения `initialize()` при injected
ошибке, crash/restart, backup restore и подтверждение компиляцией приложения
остаются **OPEN**. Поведение unsupported FGV-контейнера также не стало успешной
миграцией: источник сохраняется под новым именем, а база не открывается.

## Проверки

| Проверка | Результат |
|---|---|
| `python3 tools/fixtures/freshgram_fixtures.py verify` | **PASS**: 11 файлов, 25 canonical rows; synthetic containers и envelope data проверены против ожидаемых данных. `evidence/task04-fixture-verify.log` |
| `tools/fixtures/run_crosscheck.sh` | **PASS**: AES-IGE vector совпал с OpenSSL; AYV1/AYV2/FGV1/FGV2 расшифрованы; row-envelope открываются с ожидаемыми контекстами. `evidence/task04-crypto-crosscheck.log` |
| `tools/fixtures/run_migration_v4_probe.sh` | **REPRODUCED**: текущий upstream v4 переносит sealed text/BLOB непрозрачно; counts 4 deleted / 3 edited. `evidence/task04-migration-v4-probe.log` |
| `tools/fixtures/backup_context_probe.py` | **REPRODUCED**: AAD проходит с исходным basename и не проходит после rename. `evidence/task04-backup-context-probe.log` |
| `git diff --check` в upstream | **PASS** |
| Full app build, app-level restore/restart, stage-by-stage fault injection, downgrade | **OPEN**; upstream и downstream `AGENTS.md` запрещают сборку приложения. |

## Acceptance checklist

- Чтение FGV1/FGV2, AYV1 и поддерживаемых legacy backups оригинальным ключом:
  **OPEN**.
- Decrypt `ayu1:`/`ayu2:` и sealed BLOB по старому row context до schema v3→v4:
  **OPEN**.
- Semantic validation таблиц, ID, timestamps, revisions, entities, media paths,
  filters, secret/chat materials и profile separation: **OPEN**.
- Staging DB, `quick_check`, counts/sample hashes, atomic publish: **OPEN**.
- Crash/restart на каждом шаге, idempotency и rollback/downgrade: **OPEN**.
- Wrong-key/authentication failure на уровне приложения и восстановление из
  backup: **OPEN**; криптографические synthetic fixtures сами fail closed.
- Оригинал сохраняется при общей ошибке импорта после локальной правки; app-level
  regression coverage ещё **OPEN**.

## Debug binary

На момент проверки существует `upstream/out/Debug/freshGram` — ELF x86-64 с
debug info, размер 4,615,899,648 байт. В `out/.ninja_log` есть успешная запись
link target `Debug/freshGram`; `TDESKTOP_API_TEST=ON`. Новая правка импорта
сделана позже этого артефакта, поэтому бинарник её не содержит. Повторная
проверка Ninja невозможна: build tree настроен на `/usr/src/tdesktop`, которого
нет в этой рабочей копии (`ninja -n` сообщает permission/missing-source errors).
Сборка не запускалась согласно обоим repository `AGENTS.md`; актуальность Debug
сборки для task 04 **не подтверждена**.

## Изменения task 04

- `upstream/Telegram/SourceFiles/ayu/data/ayu_database.cpp` — ошибка импорта
  больше не превращается в успешную миграцию пустой БД.
- `tools/fixtures/migration_v4_probe.cpp`,
  `tools/fixtures/run_migration_v4_probe.sh` — probe реальной v4 migration logic.
- `tools/fixtures/backup_context_probe.py` — synthetic reproducer backup AAD.

Узкая fail-closed правка включена в аудитную ветку, но app-level regression test
не прошёл. До выполнения acceptance criteria отказ от downstream форматов и их
исходных reader-ов остаётся **NO-GO**.
