# 00 — Baseline, branch truth and synthetic fixtures

Status: **DONE для downstream v3 и контейнеров FGV1/FGV2/AYV1/AYV2/plain.**
**OPEN:** синтетический профиль upstream schema v4 (page-encrypted VFS), app-level restore,
fault injection и сборка C++.

## 1. Зафиксированные refs

| Роль | Ref | SHA | Дата | Describe |
|---|---|---|---|---|
| Upstream | `Snowy-Fluffy/freshGram:main` | `9b41d8603661b483760d9dc6b9bd3cc92ffec870` | 2026-11-06T15:23:05Z | `v7.6.0-10-g9b41d86036` |
| Downstream | `Olyaham/freshGram:downstream/telegram-7.3.1` | `92195243547322063b344e12fccbb51d7a568a7e` | 2026-10-17T17:39:11+03:00 | `9219524354` |
| Merge-base | — | `a76658ba467581dc13689b328340ec381d39d689` | 2018-08-02 | `Alpha version 1.3.11.` |

- SHA upstream не сдвинулся относительно README.
- `main` downstream и `feat/ayudata-at-rest` не использовались: рабочая ветка — только
  `downstream/telegram-7.3.1`.
- Клоны: `~/freshgram-audit-20261110/upstream` и `.../downstream`; пользовательский
  `~/freshGram` с незакоммиченными файлами не открывался и не изменялся.
- Submodule SHA совпадают у обеих сторон; upstream дополнительно содержит
  `Telegram/ThirdParty/CTranslate2`, `fastText`, `libprisma`, `range-v3`, `tesseract`.
- `KIM4` не разрешён; трактуется только как термин из пакета, не как релизная ветка.

Машиночитаемо: `evidence/refs.txt`.

## 2. Overlap matrix (`Telegram/SourceFiles/ayu`)

Полные истории: upstream 24 145 / downstream 23 072 коммитов от merge-base.
Scoped `ayu` (без merge-коммитов): upstream **720**, downstream **24**.
`Telegram/plugins_host`: upstream **146**, downstream **0**.

| Категория | Upstream | Downstream |
|---|---:|---:|
| Уникальные patch-id | 719 | 23 |
| Эквивалентные patch-id | 1 | 1 |
| Изменённые файлы (`--name-status`) | 238 | 238 |
| Added / Deleted / Modified | 108 / 20 / 110 | 20 / 108 / 110 |

Единственная эквивалентная пара:

| Patch-id | Downstream commit | Upstream commit | Тема |
|---|---|---|---|
| `cd8a47a6483044eb52f31c73d579ac1fc5dbfe35` | `2b0a984d4dfb06207df443418c21c3fa6a627614` | `9d6437fdecac5d7528ffd845582bd6c2364959dd` | обход Windows-макроса `near` |

Остальные 23 downstream-коммита уникальны; это rebase-ветка, поэтому совпадений
commit SHA нет. Список: `evidence/ayu-overlap.txt`, патчи:
`evidence/upstream-ayu.patchids`, `evidence/downstream-ayu.patchids`,
файлы: `evidence/upstream-ayu.files`, `evidence/downstream-ayu.files`.

Команда воспроизведения: `evidence/collect.sh`.

### Конфликтные зоны

110 файлов изменены обеими сторонами (кандидаты на ручной merge, не автоматический
cherry-pick):

| Зона | Файлов |
|---|---:|
| `ayu/secret` (secret chats, vault, protocol) | 21 |
| `ayu/ui` | 35 |
| `ayu/utils` | 17 |
| `ayu/features` | 16 |
| `ayu/data` | 15 |
| корень `ayu/*` | 6 |

### Feature inventory

**Только upstream (значимое):**
- plugins host/runtime/security/transport и установка плагинов;
- compose stash, deleted comments, passcode guard/strength, stories;
- локальный перевод/распознавание (`local_translate_provider`, `speech_recognition`, `language_id`);
- fresh DB v4 + page-encrypted SQLite VFS, `FreshVault` AYV1/AYV2, миграция, legacy copy;
- strip metadata.

**Только downstream (значимое):**
- snapshot/backup archive v3: plain, AYV1, FGV1, FGV2; запись всегда FGV2;
- собственная реализация secret chats (protocol/rekey/vault/model/policy/send);
- AI-транскрипция и провайдеры ASR (`transcription_*`, `voice_asr_engine`);
- `plugin_info_box`, `fagram_switch`, `file_perms.h`;
- UI/theme/shot/tiling/translator правки.

**Вывод:** ветки нельзя сводить как два независимых патчсета. 110 общих файлов
пересекаются идейно, но 719/23 патчей уникальны. Решение о retirement — задача 07,
не задача 00.

## 3. Форматы и криптография

| Формат | Magic | Layout | Ключ / AAD | Кто пишет | Кто читает | Fixture |
|---|---|---|---|---|---|---|
| FGV2 | `FGV2` | `magic(4) + nonce(12) + tag(16) + ciphertext` | AES-256-GCM; key `SHA256("freshGram/secret-chats/vault/v1" + localKey)`; AAD = context | downstream | downstream | да |
| FGV1 | `FGV1` | тот же layout | AES-256-GCM, AAD не используется (legacy) | downstream legacy | downstream | да |
| AYV1 | `AYV1` | `magic + SHA1(padded)[:16] + AES-IGE(...)`; внутри `LE32 originalSize + QByteArray(BE32 len + data)` + padding | `prepareAES_oldmtp(checksum, authKey, send=false)`, x=8 | downstream legacy, upstream `Seal` | downstream + upstream | да |
| AYV2 | `AYV2` | `magic + [BE32 blockLen + AYV1 block]* + BE32 0 + BE64 total`; block = `QByteArray(qCompress(chunk, 1 MiB))` | как AYV1 | upstream backups | upstream | да |
| plain DB | — | SQLite v3 | нет | legacy/import | downstream `AyuArchive::ReadFile` | да |
| SQLite v4 | `AYUENC01` (page VFS) | 4096-byte header + 4096-byte pages, 32 reserved bytes/page, AES-256-GCM, pageNo AAD, HMAC-derived `page-v1`/`check-v1`; journal `AYUJRN02` | master key + 16-byte salt | upstream | upstream | **OPEN** |

Код:
- `downstream/Telegram/SourceFiles/ayu/secret/secret_vault.cpp:30-34` — магии и header.
- `downstream/Telegram/SourceFiles/ayu/secret/secret_vault.cpp:46-60` — derivation FGV.
- `downstream/Telegram/SourceFiles/ayu/data/ayu_archive.h:22-73` — чтение plain/AYV1/FGV1/FGV2.
- `downstream/Telegram/SourceFiles/ayu/data/ayu_encryption.h:31-32` — `ayu1:` / `ayu2:`.
- `downstream/Telegram/SourceFiles/ayu/data/ayu_database_backup.cpp:48-58` — snapshot/backup paths и контексты.
- `downstream/Telegram/SourceFiles/ayu/data/ayu_database.cpp:747` — `kLatestVersion = 3`.
- `upstream/Telegram/SourceFiles/ayu/data/fresh_vault.cpp:24-27,70-84,173-204` — AYV1/AYV2.
- `upstream/Telegram/SourceFiles/ayu/data/fresh_encrypted_vfs.cpp:22-29,288-356` — page VFS.
- `upstream/Telegram/SourceFiles/ayu/data/ayu_database.cpp:273,748` — schema v4 и миграция.
- `upstream/Telegram/SourceFiles/ayu/utils/fresh_storage_migration.cpp:16-30` — `ayudata.* → freshdata.*`.

### Baseline hazard (подтверждён кодом)

`fresh_storage_migration.cpp:29` переименовывает `ayudata.enc` → `freshdata.enc`.
`FreshVault::IsSealed` понимает только `AYV1`/`AYV2`, а downstream пишет `FGV2`.
Следовательно, после переименования upstream не откроет downstream snapshot;
plain fallback запрещён. Это FG-P0-001, регрессия — задача 04.

## 4. SQLite schema

- **v3 (downstream, 19 таблиц):** `SchemaVersion`, `DeletedMessage`, `EditedMessage`,
  `DeletedDialog`, `DeletedExtra`, `DeletedMarkup`, `KeptDialog`, `KeptTopic`,
  `KnownUser`, `LocalPin`, `PeekedStatus`, `PeekRestore`, `RegexFilter`,
  `RegexFilterGlobalExclusion`, `SecretChat`, `SecretMessage`, `SecretState`,
  `SpyMessageRead`, `SpyMessageContentsRead`.
- **v4 (upstream, 21 таблица):** v3-набор без `DeletedMessage`/`EditedMessage`,
  плюс `DeletedMessageV2`, `EditedMessageV2`, `DeletedRank`, `ComposeStash`.
  Миграция v4 создаёт/наполняет V2 и удаляет старые таблицы
  (`fresh_migration_v4.cpp:417+`).

Фикстуры задачи 00 — **v3**, потому что это формат downstream-ветки и всех
проверяемых контейнеров. v4 профиль остаётся OPEN: это не один sealed-контейнер,
а SQLite-файл под page-VFS, для него нужен отдельный генератор/тест.

## 5. Синтетические фикстуры

Генератор: `tools/fixtures/freshgram_fixtures.py` (schema manifest v1).
Никаких реальных `tdata`, ключей и профилей не читает. Ключ выводится из
публичной синтетической строки, поэтому файлы безопасны для репозитория.

Состав:
- 19 таблиц, 25 canonical rows;
- deleted/edited сообщения, реакции, comments, markup, kept dialogs/topics,
  known users, local pins, filters (включая legacy-контекст), secret chat/message,
  media paths, коллизия литеральных префиксов `ayu1:`/`ayu2:`;
- positive profiles: `fgv2` (snapshot + backup), `fgv1`, `ayv1`, `ayv2`, `plain`,
  `legacy-plain`;
- negative profiles: `corrupt-tag`, `wrong-context`, `truncated`, `wrong-key`.

Ключи и контексты:
- localKey = 256 синтетических байт; manifest хранит seed, `SHA256(localKey)` и
  `SHA256(vaultKey)`, но не выдаёт это за production fingerprint.
- snapshot context: `ayu-snapshot-v1`;
- backup context: `ayu-backup-v1:<basename>`;
- row AAD: `ayu-row-v1:<table>:<userId>:<dialogId>:<messageId>:<field>`;
- regex AAD: `ayu-regex-filter-v2:<dialog|shared>:<dialogId>:<idLen>:<id>:text`,
  legacy: `ayu-row-v1:RegexFilter:0:<dialogId>:0:text`;
- secret chat AAD: `chat:<userId>:<chatId>`;
- secret message AAD: `msg:<userId>:<chatId>:<randomId>`.

Manifest: `fixtures/manifest.json` (exact rows, sha256, dataset hash).
Checksums: `fixtures/SHA256SUMS`.

### Файлы

| Profile | Format | Size | SHA256 (16) | Path |
|---|---|---:|---|---|
| fgv2 | FGV2 | 122912 | `ecdc2683d8d62ee8` | `synthetic-v3/fgv2/tdata/ayudata.enc` |
| fgv2 backup | FGV2 | 122912 | `d5d096b5348d1374` | `synthetic-v3/fgv2/tdata/ayu_backups/ayudata_backup_1700000000.enc` |
| fgv1 | FGV1 | 122912 | `1ce7e25f3bd5d67c` | `synthetic-v3/fgv1/tdata/ayudata.enc` |
| ayv1 | AYV1 | 122916 | `8dc9fe07d4ed1ccd` | `synthetic-v3/ayv1/tdata/ayudata.enc` |
| plain | PLAIN | 122880 | `9a0eeb1c9aa2fac7` | `synthetic-v3/plain/tdata/ayudata.db` |
| ayv2 | AYV2 | 5832 | `b4d6f302cbb66105` | `synthetic-v3/ayv2/tdata/fresh_backups/freshdata_backup_1700000000.enc` |
| corrupt-tag | FGV2 | 122912 | `be08470ba68459b4` | `synthetic-v3/corrupt-tag/tdata/ayudata.enc` |
| wrong-context | FGV2 | 122912 | `5544a7967ab22fbf` | `synthetic-v3/wrong-context/tdata/ayudata.enc` |
| truncated | FGV2 | 122905 | `8bf9492c4e5cd79b` | `synthetic-v3/truncated/tdata/ayudata.enc` |
| wrong-key | FGV2 | 122912 | `9443840dd3c46076` | `synthetic-v3/wrong-key/tdata/ayudata.enc` |
| legacy-plain | PLAIN | 122880 | `2d69f300bbff87d4` | `synthetic-v3/legacy-plain/tdata/ayudata.db` |

`dataset_sha256 = e8da85db666706a01b515f1916c29d76207269097eca6bb626947d43cec0a553`.

## 6. Проверки

```
cd ~/freshgram-audit-20261110
python3 tools/fixtures/freshgram_fixtures.py generate
python3 tools/fixtures/freshgram_fixtures.py verify
tools/fixtures/run_crosscheck.sh
evidence/collect.sh
```

Фактический результат:

```
OK: 11 files, 25 canonical rows
AES-IGE vector matches OpenSSL
AYV1/AYV2/FGV1/FGV2 fixtures authenticate and decrypt byte-identically to the plain snapshot
row-level ayu2/FGV1 envelopes open under their exact AAD contexts
```

Что именно проверено:
1. `PRAGMA integrity_check == ok` при генерации; plain DB 122 880 байт.
2. Каждый positive snapshot открывается, все 19 таблиц сравниваются с canonical
   builder по count и sha256; row-level `ayu1:`/`ayu2:` и BLOB FGV1/FGV2
   расшифровываются с точными AAD, включая legacy regex.
3. Secret chat/message payloads сверяются по полям; `chatId`/`randomId` —
   row-колонки и AAD, в payload их нет by design.
4. Negative profiles отвергаются (tag, context, truncation, key).
5. Независимый C/OpenSSL тест `tools/fixtures/ayv_crosscheck.c`:
   AES-IGE vector совпадает с OpenSSL `AES_ige_encrypt`; AYV1, AYV2, FGV1, FGV2
   и FGV2-backup дают байт-в-байт тот же SQLite, что plain fixture; отдельно
   открыты row-level `ayu2` text и FGV1 blob.
6. AYV1/AYV2 round-trip на границах 0/1/15/16/17/4096 байт и multi-block >1 MiB.

## 7. Restore semantics (что зафиксировано)

- Downstream пишет snapshot всегда FGV2 (`ayu_database_backup.cpp:405-449`);
  backup — FGV2 с context от basename.
- Downstream reader принимает plain, AYV1, FGV1, FGV2; `NeedsMigration()` истинно
  для всего, кроме FGV2 (`ayu_archive.h:29-73`).
- Upstream backup пишет AYV2; reader `FreshVault` принимает AYV1/AYV2.
- Upstream migration переименовывает `ayudata.*` в `freshdata.*`, включая
  `ayudata.enc → freshdata.enc`; FGV2 при этом не читается. Риск потери данных
  подтверждён; приложение обязано сделать проверяемую миграцию/бэкап до rename.
- App-level выбор backup, rollback после падения и поведение при disk-full **не
  проверялись** — задача 04/06, остаётся OPEN.

## 8. Открытые пункты

1. **OPEN:** генератор и round-trip для upstream schema v4 / `AYUENC01` page VFS,
   включая journal `AYUJRN02`.
2. **OPEN:** запуск реального downstream/upstream C++ reader на фикстурах;
   сейчас независимая проверка сделана на C/OpenSSL, но не на коде приложения.
3. **OPEN:** ASan/UBSan/TSan, fault injection (RNG, EVP, rename, disk full,
   crash/power loss, concurrent shutdown) — задача 06.
4. **OPEN:** app-level restore/rollback и проверка, что FGV2 не переименовывается
   до конвертации в AYV1/AYV2.
5. **OPEN:** решение по 719/23 уникальным патчам и 110 общим файлам — задача 07.
6. **NOT AN ISSUE:** литеральные `ayu1:`/`ayu2:` без валидного FGV envelope
   остаются plaintext и не ломают чтение (проверено фикстурой fakeId=4).

## 9. Артефакты

- `tools/fixtures/freshgram_fixtures.py` — генератор/верификатор.
- `tools/fixtures/ayv_crosscheck.c` — независимый OpenSSL/zlib reader.
- `tools/fixtures/run_crosscheck.sh` — сборка и cross-check.
- `fixtures/manifest.json`, `fixtures/SHA256SUMS`.
- `evidence/collect.sh`, `evidence/refs.txt`, `evidence/ayu-overlap.txt`,
  `evidence/*-ayu.patchids`, `evidence/*-ayu.files`.
