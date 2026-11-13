# 07 — Consolidation decision and downstream retirement

## Решение

**NO-GO: не переключать existing downstream-профили на pinned upstream и не
снимать downstream с сопровождения.** Главный блокер — подтверждённый
FG-P0-001: downstream FGV1/FGV2 snapshots и row-envelopes не конвертируются
upstream migration reader-ом. Перенос названий файлов может оставить профиль
нечитаемым; upstream уже не должен принимать его как plaintext или открывать
пустую актуальную базу.

Это решение относится к замене приложения/формата профиля. Standalone VFS,
plugin-storage, fixture и PFS tests дают полезные результаты, но не заменяют
проверенную миграцию и не разрешают destructive switch-over.

## Подтверждённые основания

1. `results/00-baseline-and-fixtures.md`: downstream schema v3 и контейнеры
   FGV1/FGV2/AYV1/plain зафиксированы synthetic fixtures; upstream v4 page VFS
   формат и app-level restore остаются открытыми. В scoped AYU сравнение — 719
   upstream-only и 23 downstream-only patch-id, 110 совместно изменённых файлов.
2. `results/01-encrypted-vfs.md`: standalone page VFS проверяет crypto faults,
   corrupt pages, journal replay и simulated ENOSPC; full app build, concurrent
   VFS/rekey и real power-loss recovery не подтверждены.
3. `results/02-plugin-grants.md` и `results/03-plugin-storage-and-queues.md`:
   core/standalone checks проходят; manager integration закрыта не полностью из-за
   отсутствующего `wasmtime.hh`, а Windows/macOS sandbox не запускались.
4. `results/04-legacy-format-migration.md`: синтетический v4 probe показывает
   opaque перенос `ayu1:`/`ayu2:` TEXT и FGV1/FGV2 BLOB; backup basename change
   ломает FGV2 AAD. Narrow import-failure fix сохраняет источник, но converter,
   staged publish, restart, restore и downgrade не реализованы/не проверены.
5. `results/05-port-unique-downstream.md`: PR #1–#5 и PFS/translation follow-ups
   уже представлены в pinned upstream. Оставшиеся cloud ASR, tiling и косметические
   функции не меняют NO-GO по данным; no duplicated protocol/security port.
6. `results/06-validation-ci.md`: отдельные regression harnesses проходят, но
   current app build не проверен, а полный CI/cross-platform/runtime acceptance
   не пройдены.

## Snapshot vs encrypted VFS: сравнение по измеренным данным

- Downstream snapshot migration материализует старую SQLite image в памяти перед
  `sqlite3_deserialize`; upstream использует page-encrypted VFS с page-level
  authenticated IO и journal authentication. Это разные storage architectures,
  а не два совместимых контейнера.
- Для upstream VFS synthetic microbenchmark измерил 1000 транзакций по 10 INSERT:
  `synchronous=NORMAL` — 50 ms, `FULL` — 62 ms на локальном btrfs в тёплом кэше.
  Это около +12 µs/commit или +24% на этом искусственном workload. Сравнения
  startup/memory/I/O на representative real profile нет.
- Synthetic fixture содержит SQLite image 122,880 bytes и 25 canonical rows;
  это не репрезентативная оценка размера пользовательского профиля.
- Нельзя честно ранжировать обе схемы по реальным startup/RSS/disk throughput,
  crash recovery или backup latency без разрешённой копии реального профиля.
  Эти метрики остаются **OPEN**.

## Миграционные барьеры перед будущим GO

До переключения необходимы все пункты:

- reader для downstream FGV1/FGV2/AYV1 и старых backup formats с исходным ключом
  и контекстом; явное различение wrong key, corrupt и missing key;
- расшифровка row-level TEXT/BLOB и secret-chat payloads до v3→v4 schema
  remapping;
- семантическая проверка IDs, revisions, timestamps, entities, filters, media,
  secret-chat state и profile separation;
- staging database, `quick_check`, counts/sample hashes и atomic publish;
- fault injection на каждом migration stage, restart/idempotency, rollback и
  downgrade, подтверждающие чтение исходного формата;
- тестирование на **копии** representative real profile только после отдельного
  явного разрешения владельца. Production `tdata`, live keys и профили в этом
  аудите не открывались.

Без этих evidence нельзя утверждать «no data silently lost», публиковать
пользовательский переход или удалять исходные snapshot/backups.

## Compatibility и maintenance policy

| Профиль | Storage/schema | Текущий результат |
|---|---|---|
| Downstream 7.3.1 | v3 SQLite, FGV1/FGV2, `ayu1:`/`ayu2:` row-envelope, имя/AAD-sensitive backups | Читается downstream; поддерживаемый converter в upstream отсутствует. |
| Upstream 7.6 pinned | schema v4 и `AYUENC01` page VFS; snapshot/backup reader AYV1/AYV2 | Свои форматы читаются; существующие downstream FGV profiles не подтверждены и не должны переименовываться как способ миграции. |

- Оставить downstream ref `downstream/telegram-7.3.1` доступным для rollback и
  чтения исходных профилей до прохождения acceptance выше. Не удалять legacy
  reader/backup и не чистить пользовательские каталоги в рамках этого аудита.
- Для последующих upstream sync фиксировать SHA, сравнивать merge-base,
  patch-id и файл/feature overlap. Изменения в 110 общих AYU-файлах переносить
  вручную с учетом 7.3.1→7.6 API/schema/MTProto, не cherry-pick-ить пачкой.
- Сохранять тесты, original author attribution и лицензии третьих сторон. Для
  AIAPI/voice-asr при возможном переносе сохранить upstream metadata и MIT
  notices; до отдельного data-egress/privacy решения провайдеры не переносить.
- После прохождения миграционных тестов подготовить backup/restore guide,
  warning, downgrade procedure и compatibility version matrix до объявления GO.

## Cleanup / release checklist

- **Downstream retirement:** не выполнен и запрещён текущим NO-GO.
- **Пользовательский `~/freshGram`:** не открывался и не изменялся.
- **Аудитные клоны и fixture backups:** сохранены; исходные data не удалялись.
- **Patch inventory:** `results/00-baseline-and-fixtures.md`,
  `results/05-port-unique-downstream.md`, `evidence/ayu-overlap.txt` и patch-id
  manifests сверены; новые downstream security fixes поверх upstream не
  дублировались.
- **Final diff/CI:** `git diff --check` для upstream проходит. Full app build и
  CI для pinned source не запускались по repository `AGENTS.md`; часть manager
  tests заблокирована отсутствующим `wasmtime.hh`. Полный acceptance не зелёный.
- **Debug:** существующий `out/Debug/freshGram` не содержит task 04 правку;
  current Debug build остается **UNVERIFIED**.

**Итог:** downstream остаётся доступной compatibility/rollback веткой. GO к
консолидации возможен только после неразрушающего converter-а и полного
миграционного evidence; текущие результаты поддерживают только NO-GO.
