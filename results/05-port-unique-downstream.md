# 05 — Downstream delta and port decisions

Статус: **SCOPED AYU INVENTORY COMPLETE; FULL CORE/FEATURE ACCEPTANCE OPEN.**
Security/protocol fixes already included in the pinned upstream are not duplicated.
Некоторые продуктовые улучшения остаются кандидатами на отдельное решение; их
функциональные UI/runtime проверки и полное сравнение core API/submodules не
выполнены.

## База и метод

- Upstream: `Snowy-Fluffy/freshGram@9b41d8603661b483760d9dc6b9bd3cc92ffec870`.
- Downstream: `Olyaham/freshGram:downstream/telegram-7.3.1@92195243547322063b344e12fccbb51d7a568a7e`.
- В scoped `ayu` истории 24 downstream-коммита, все авторства Olyaham. Patch-id
  сравнение даёт 1 точное эквивалентное изменение и 23 уникальных; единственное
  точное совпадение — исправление Windows `near` macro (`2b0a984d4dfb` /
  upstream `9d6437fdecac`). Полная таблица SHA и patch-id сохранена в
  `evidence/ayu-overlap.txt`, `evidence/downstream-ayu.patchids` и
  `evidence/upstream-ayu.patchids`.
- PR #1–#5 проверены по upstream commit graph и текущему коду. Все пять PR
  commits достижимы из закреплённого upstream HEAD. Более поздние downstream
  follow-up-коммиты сверены по конкретным полям/веткам состояния, а не только по
  patch-id.
- В итоговых репозиториях новые продуктовые функции не cherry-pick-ились и код
  из downstream не копировался. Поэтому attribution/licensing не изменялись.
  Для AIAPI/voice-asr downstream содержит отдельные MIT attribution/source
  metadata; их потребуется сохранить при любом будущем переносе.

## Commit inventory

Короткие идентификаторы однозначно разрешаются через evidence-файлы выше.

| Downstream commit | Patch-id | Изменение и классификация |
|---|---|---|
| `ad1ca2bd504e` | `af0753af4fe7` | Rebase на Telegram 7.3.1 (`9,455` изменённых файлов); core API/TL schema/MTProto/submodule snapshot — **superseded as baseline** более новым pinned upstream 7.6, не AYU-функция для cherry-pick. Полная классификация всех core-file deltas здесь не выполнена (**OPEN**). |
| `5270599c21b2` | `6ad0d1491ad4` | Provider settings, локальные credential vault и транскрибация интегрированы со старым downstream-хранилищем; **unique**, не переносить вместе с несовместимой Ayu vault/migration моделью. |
| `430ec9f3a4cd` | `514d1a327138` | 7.3.1 compatibility shims плюс пропущенный `mkpath`/write completion в fake-passcode storage; shim **superseded**, storage fix **unique/open**: downstream `FileWriteDescriptor::finish()` возвращает статус и доступен вызывающему, upstream API — private `void finish()` с async write, поэтому корректный перенос требует отдельного storage API дизайна и regression test. |
| `cc730419347f` | `6e4be41d0575` | Chat theme background для message shot; текущее upstream рисует через `ChatTheme` background cache, **semantically superseded**; pixel/UI проверка **OPEN**. |
| `21feac0feef6` | `1d6459bf462b` | Порядок compositing pattern, base и HiDPI geometry для message shot; upstream использует актуальный ChatTheme cache pipeline, **semantically superseded**; pixel/UI проверка **OPEN**. |
| `4a2cdbd9e41d` | `44f0ee4c9c38` | Отдельный frameless режим для tiling WM/Wayland; **unique** desktop UI, отложен до отдельного продукта/Wayland UI теста. |
| `72ce736f34ff` | `53b1fb584ba7` | Возврат stock theme/icons/fonts и миграция старых appearance defaults; **unique cosmetic/rebrand**, не переносился в security/migration срез; visual migration **OPEN**. |
| `61356f778b48` | `27bf79c87b50` | Rebrand/настройки внешних ASR providers; брендовые изменения не портируются как функция, ASR рассматривается вместе с `e42374` и `527059`. |
| `e42374d8190f` | `9056b580a036` | AiApi discovery, cloud transcript providers, provider settings/UI и Rust third-party crates; **unique**, отложено до отдельного data-egress/privacy review и mock-provider/e2e проверки. |
| `a36cf045da7f` | `5e0e25491dd6` | Audio bounds/cancellation/private temp storage/proxy policy для облачной транскрибации и PFS follow-ups; PFS семантика **already upstream** PR #4, ASR policy относится к отложенной cloud-transcription функции. |
| `2b0a984d4dfb` | `cd8a47a64830` | Windows `near` macro compatibility; единственный exact patch-id match, **already upstream** `9d6437fdecac`. |
| `74f2456b7f57` | `22f5b3a09932` | Secret chats без local passcode и без purge при его удалении; **intentionally dropped**: upstream passcode gate/purge сохраняет at-rest security boundary для secret-chat state. Ослаблять его без нового key lifecycle нельзя. |
| `fb4426b4a300` | `5c5b539d28c9` | Emoji/identicon verification UI и threshold refinements; rotation thresholds **already upstream** PR #4, emoji display **intentionally omitted** в upstream, визуальное решение сохранено как product choice. |
| `63fe61ed8aac` | `1b7652183df6` | Экспорт formatters для disposable visual-verification probes; не отдельная end-user функция, тестовый helper удалён последующим cleanup. |
| `3ff06f4411fc` | `efb89005f054` | Manual consent перед отправкой текста secret chat provider-у; **already upstream** PR #5 (`37b299dfe1`): показывает provider, повторно проверяет его identity, авто-перевод secret chat не запускается. |
| `c37e17c9d079` | `132778a95de2` | Переключатели reaction mark и service-time badge; **unique cosmetic UI**, отложено до UI acceptance test. |
| `f27d5ae56548` | `0cfa3c958160` | Default reaction mark off и укороченное имя настройки; **unique preference/default**, отложено вместе с предыдущей UI группой. |
| `ad3d7d8ebe45` | `d49275ba289c` | Сохранение visual verification hash через PFS; **already upstream** PR #4 — текущий upstream фиксирует hash отдельно от rotated working key. |
| `b5f1d8aa3d6a` | `03d3afa7171e` | Qt5 JSON `toInteger()` compatibility; **not applicable/superseded** в закреплённом 7.6 upstream toolchain/API. |
| `468023b104ab` | `7ce41a5812b0` | Не терять входящий secret chat при закрытии prompt; **already upstream** PR #4 (`strictCancel` и проверка активного chat перед показом prompt). |
| `bcc4d27a9658` | `eb1ceb71aac1` | Persist/recover незавершённого PFS exchange; **already upstream** PR #4: extras сериализуют outgoing exchange, key material, start time и повторяемый ответ. |
| `997bc4ee00e3` | `16413de984fe` | Удаление одноразовых probes/docs/workflows; **test cleanup**, не end-user feature; оставшиеся проверяемые standalone tests описаны в upstream. |
| `4819a40ebfa4` | `0dd1bba9d393` | Удержание key fingerprint на ordered packet path и provider identity boundary; **already upstream**: PR #4 обрабатывает pending packets с fingerprint, PR #5 привязывает consent к provider identity. |
| `e2b45cb41cdc` | `7a1736794a5d` | Продвижение pending PFS key по первому валидному new-key packet при потерянном CommitKey; **already upstream** PR #4. |

## Проверка PR #1–#5 и downstream follow-ups

| PR | Upstream commit | Проверенный смысл |
|---|---|---|
| #1 local IPC reentrancy | `c767b0d9cc6d` | Reentrant local IPC handling в `core/sandbox.cpp`; commit ancestor pinned HEAD. |
| #2 crash trace permissions | `6e4457570f79` | Ограничение файла crash trace до owner-only; commit ancestor pinned HEAD. |
| #3 DC/auth migration failover | `44883c9c278f` | Валидация DC, auth import/export failover и migration waiters; commit ancestor pinned HEAD. |
| #4 secret chat PFS | `62119e0a31fa` | Protocol state machine, persisted exchange/old-key handling, out/in thresholds, visual hash preservation, valid-packet promotion и prompt lifetime. Проверены downstream commits `bcc4d27`, `ad3d7d8`, `e2b45c`, `4819a4`, `468023`; их релевантная семантика присутствует в текущем upstream. |
| #5 secret translation consent | `37b299dfe167` | Consent до открытия translate flow с отображением provider; provider identity recheck; silent auto-translation secret chats запрещён. Downstream `3ff06f4` повторяет этот consent design. |

PR references были изучены как desktop-код; изменения не копировались. Mobile
ориентиры проверены: Nagram и Nagram XF используют Telegram `SecretChatHelper`
PFS; XF key view показывает identicon/hex, а не downstream custom emoji. Nagram XF
имеет внешние transcription provider settings; Extraless имеет локальный Vosk
transcriber и отдельные provider preferences; обычный Nagram использует штатный
Telegram transcription API. Ни один Android-клиент не моделирует desktop
Wayland tiling или FreshGram message-shot pipeline. Это архитектурное сравнение,
не доказательство desktop parity.

## Core 7.3.1 → 7.6 и integration hooks

- Commit `ad1ca2bd504e` переносит downstream baseline на Telegram Desktop 7.3.1;
  целевой upstream checkout основан на более новом Telegram Desktop 7.6. Поэтому
  старые generated API/TL bindings и submodule pins не переносились отдельно поверх
  целевой ветки.
- Проверенные для функций этого аудита integration boundaries — secret-chat
  manager/bridge, message-shot UI, recognition/transcription, `translate_box` и
  provider interfaces. Для них проверялись upstream equivalents и актуальные
  upstream call sites; широкий 7.3.1→7.6 API/submodule diff по всем core-файлам
  не проходил отдельную классификацию или build validation (**OPEN**).
- Existing secret-translation hook находится вне `ayu/` в
  `Telegram/SourceFiles/boxes/translate_box.cpp` и уже реализует upstream PR #5;
  дополнительных hooks вне `ayu/` не добавлялось, повторные security hooks не
  создавались.

## Port decisions и открытые тесты

- **Не дублировать:** fixes из PR #1–#5 и PFS/consent follow-ups уже есть в
  upstream; перенос поверх них создал бы вторую реализацию.
- **Не ослаблять:** downstream no-passcode secret-chat policy противоречит
  upstream at-rest policy; принятие этого изменения требует отдельного key
  lifecycle/security design.
- **Оставить кандидатами:** cloud transcription/API providers, frameless tiling,
  reaction/service badges и custom emoji verification presentation. Для них
  требуются отдельные privacy/UI acceptance criteria; сейчас тесты либо отсутствуют,
  либо удалены cleanup-коммитом. В текущем security/migration аудите они не
  перенесены.
- **Storage follow-up:** downstream commit `430ec9f` замечает failed
  `QDir::mkpath` и возвращает результат `FileWriteDescriptor::finish()`. В
  upstream `FileWriteDescriptor` имеет асинхронную запись и private `void
  finish()`, поэтому downstream diff нельзя применить без изменения общей
  storage abstraction. Failure injection и standalone regression test для этой
  записи **OPEN**.
- **Screenshot fixes:** current upstream уже композитит shot с `ChatTheme`
  cached background; отдельного screenshot golden/pixel test и ручного UI
  comparison нет (**OPEN**).
- **Функциональные UI/protocol tests уникальных отложенных features:** не заявлены
  как пройденные. PFS standalone tests проверяются в task 06; translator UI,
  tiling, shot visuals, custom key emoji и cloud provider egress требуют runtime
  или специализированных tests.

Полная task 05 acceptance остаётся **OPEN** до core API/submodule review и
функциональных UI/protocol tests отложенных features. Общий переход остаётся
**NO-GO** по FG-P0-001 из task 04 независимо от этих feature decisions.
