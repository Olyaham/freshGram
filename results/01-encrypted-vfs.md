# 01 — Encrypted VFS: fail-closed errors, durability, fault injection

Статус: **DONE для standalone VFS.** Полная сборка Telegram не запускалась
(`upstream/AGENTS.md` запрещает сборку); проверен только VFS + vendored SQLite
в отдельном harness.

База: `Snowy-Fluffy/freshGram@9b41d8603661b483760d9dc6b9bd3cc92ffec870`.

## 1. Изменённые файлы

| Файл | Строки (после правки) | Что изменено |
|---|---|---|
| `upstream/Telegram/SourceFiles/ayu/data/fresh_encrypted_vfs.cpp` | 75–101 | `Derive()` возвращает `bool`, проверяет `HMAC` и размер, чистит результат при ошибке |
| то же | 103–106 | `RandomBytes()` возвращает `bool`; нулевой fallback удалён |
| то же | 109–158 | `XorStream()` возвращает `bool`, проверяет offset/size/overflow, не мутирует данные при ошибке |
| то же | 187–221 | `DecryptPage()` различает `Ok` / `Auth` / `Error` |
| то же | 325–341 | `MakeMainHeader()` fail-closed, `check` очищается |
| то же | 343–372 | `ReadHeader()` проверяет magic, version и key check через `CRYPTO_memcmp` |
| то же | 389–410 | `ReadPage()`: all-zero physical page → `SQLITE_CORRUPT`; auth → `SQLITE_CORRUPT`, EVP error → `SQLITE_IOERR_READ` |
| то же | 590–606 | `Truncate(0)` сбрасывает `written` |
| то же | 608–620 | `Sync()`: сначала sync данных, затем MAC, затем повторный sync |
| то же | 701–756 | `Open()` проверяет RNG/Derive, закрывает файл при ошибке; файл с заголовком без целой первой страницы → `SQLITE_NOTADB` |
| `upstream/Telegram/SourceFiles/ayu/data/ayu_database.cpp` | 833–855 | ошибки `PRAGMA`/`file_control` больше не игнорируются; `synchronous = FULL` вместо `NORMAL` |

`fresh_encrypted_vfs.cpp` проходит `-fsyntax-only`; harness компилирует и
линкует оба VFS (новый и старый из `HEAD`) с vendored `sqlite3.c`.

## 2. Закрытые инварианты

- `RAND_bytes != 1` → ошибка вызывающему; nonce/salt никогда не заменяются нулями.
- Ошибка `HMAC`/`EVP_*` → `SQLITE_IOERR_READ` или `SQLITE_IOERR_WRITE`; буфер не
  затирается нулями с последующим `SQLITE_OK`.
- Повреждённая/подменённая страница → `SQLITE_CORRUPT` (GCM tag не совпал).
- All-zero физическая страница → `SQLITE_CORRUPT`, а не «легальная дырка».
- Обрезанный заголовок (< 64 байт) и заголовок без целой первой страницы
  (< 8192 байт) отклоняются при `Open`.
- Journal: MAC пишется только после sync содержимого; journal без валидного MAC
  игнорируется; hot journal с валидным MAC откатывает незакоммиченную транзакцию.
- `Truncate(0)` journal сбрасывает `written`, чтобы старый MAC не «ожил».

## 3. Harness и воспроизведение

```sh
cd ~/freshgram-audit-20261110
./tools/vfs-tests/run.sh
```

Скрипт собирает `tools/vfs-tests/vfs_test.cpp` + `fresh_encrypted_vfs.cpp` +
`sqlite3.c`, прогоняет новый VFS, затем старый VFS из `HEAD` в режиме
`--zero-only`. Логи: `evidence/vfs-tests.log`.

С ASan/UBSan:

```sh
ASAN_OPTIONS=detect_leaks=1 \
VFS_TEST_FLAGS="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer" \
./tools/vfs-tests/run.sh
```

Лог: `evidence/vfs-tests-asan.log`. Ошибок sanitizer'ов нет.

### Покрытые сценарии (57 проверок нового VFS + 4 проверки old VFS)

| Сценарий | Ожидание | Результат |
|---|---|---|
| multi-page профиль, reopen | все строки читаются | ok |
| неверный ключ | отказ | ok |
| bitflip в ciphertext | `SQLITE_CORRUPT` | ok |
| обрезанная страница | отказ | ok |
| короткий заголовок (40 байт) | отказ при open | ok |
| заголовок + часть первой страницы (5000 байт) | `SQLITE_NOTADB` | ok |
| испорченный key check | отказ при open | ok |
| all-zero страница, новый VFS | `SQLITE_CORRUPT` | ok |
| all-zero страница, old VFS | `SQLITE_OK` (регресс подтверждён) | ok |
| RNG fail при создании БД | отказ; после восстановления RNG БД создаётся | ok |
| RNG fail при nonce journal | ошибка записи; старые данные читаются | ok |
| EVP CTR encrypt fail | ошибка записи; старые данные читаются | ok |
| EVP GCM decrypt fail | ошибка чтения; данные читаются после снятия fault | ok |
| HMAC fail при записи | ошибка записи; старые данные читаются | ok |
| HMAC fail при open | БД не открывается | ok |
| forged journal без MAC | journal игнорируется, БД читается | ok |
| crash: hot journal + изменённый main | rollback до 120 строк, `integrity_check = ok` | ok |
| ENOSPC/short write в journal (RLIMIT_FSIZE 4 KiB) | транзакция с ошибкой; 120 строк читаются | ok |

`CrashTest` дополнительно проверяет, что main-файл в снимке отличается от
закоммиченного образа, а journal содержит ненулевой MAC. То есть откат идёт
именно через replay hot journal, а не потому, что main не успел измениться.

## 4. `synchronous = FULL`: цена

Микробенчмарк: 1000 транзакций × 10 INSERT, btrfs (`/tmp/opencode/bench-btrfs`),
`journal_mode = TRUNCATE`:

| `synchronous` | Время |
|---|---:|
| `NORMAL` (1) | 50 ms |
| `FULL` (2) | 62 ms |

Это +24 % на 1000 коммитов в тёплом кэше, абсолютная разница ~12 µs/коммит.
Для профиля с редкими записями выбрана durability `FULL`; на реальном диске
и при холодном кэше разница будет выше. Лог: `evidence/vfs-bench.txt`.

## 5. Открытые пункты

- **Short write в main-файл** (частичная запись страницы + ошибка на уровне ОС)
  не инжектился отдельно; покрыт только journal-путь через `RLIMIT_FSIZE`.
  Для main нужен fault-injecting base VFS или `LD_PRELOAD`; пока OPEN.
- **Power loss на железе** не воспроизводился; `CrashTest` — программная
  эмуляция (копия main+journal в момент незакоммиченной транзакции).
- **Concurrent connections / lock-unlock / rekey** не проверялись: harness
  однопоточный, один ключ на процесс. OPEN.
- **Backup/temp/plain пути**: harness проверяет main/journal; backup-файлы и
  plain-режим не входят в этот тест. OPEN для задачи 02/03.
- **GCM nonce**: 96-битный random nonce на каждую запись страницы. Birthday
  bound ~2^48 записей; для профиля приемлемо, но отдельного счётчика/деривации
  от page generation нет. Риск зафиксирован, не блокер.
- **All-zero страница**: fail-closed может отвергнуть легальную sparse-страницу,
  созданную расширением файла. В текущем VFS страницы всегда пишутся целиком,
  поэтому легального пути нет; если появится `xTruncate`-расширение main,
  решение нужно пересмотреть.
- Полная сборка Telegram и app-level restore/migration не запускались.
