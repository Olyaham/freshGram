# 02 — Plugin grants: narrowing across updates

Статус: **FIX IMPLEMENTED; ACCEPTANCE PARTLY OPEN.** Core source checks and the
standalone permission harness pass. The plugin-host manager tests and UI runtime
path remain unverified because the checkout lacks `wasmtime.hh` and project
builds are disallowed by `upstream/AGENTS.md`.

База: `Snowy-Fluffy/freshGram@9b41d8603661b483760d9dc6b9bd3cc92ffec870`.
Рабочее дерево: `~/freshgram-audit-20261110/upstream`; пользовательский checkout
не затронут.

## FG-P1-004 — Permission widening on plugin update

- **Severity:** P1 capability escalation при обновлении уже установленного
  плагина; precondition — обновлённый плагин уже проходит доверенный install
  flow. Это не zero-click RCE.
- **Baseline source:** `Telegram/plugins_host/src/fgpl/manager.cpp` — обновление
  оставляло прежние permission IDs; `permissions.cpp` строил `net.local` ports и
  `fs.folder` write-mode из нового manifest. Найдено на закреплённом commit,
  указанном выше.
- **Threat model:** изменённый или скомпрометированный пакет того же издателя
  запрашивает дополнительные loopback-порты, запись в выбранную папку или
  доступ ко всем чатам. Без повторного решения эти расширения могли попадать в
  broker grants по сохранённому ID.
- **Reproducer:** `Telegram/plugins_host/tests/test_manager.cpp`,
  `TestScopedGrantUpdate()`: подписанные v1/v2 фикстуры меняют
  `8080 → 8080-65535`, `read → write` и `selected → all`. Тест исходником
  добавлен, но его исполнение **pending** из-за отсутствующего `wasmtime.hh`.
- **Regression coverage:** `test_install.cpp::TestPermissions`,
  `test_manifest.cpp::TestLocalPorts` / `TestFolderPermission` и
  `test_manager.cpp::TestScopedGrantUpdate` / `TestInstallPolicy`. Последние
  manager-тесты не запускались; не считать их пройденными.

## Изменения

| Файл | Область после правки | Изменение |
|---|---:|---|
| `plugins_host/src/fgpl/permissions.cpp` | 39–134, 220–275 | Эффективные порты — пересечение одобренных и запрошенных диапазонов; write-доступ только при сохранённом одобрении; `NewRequests()` учитывает параметрическое расширение и некорректные диапазоны |
| `plugins_host/src/fgpl/manager.cpp` | 192–251, 520–644 | Сохранение/загрузка диапазонов и folder write; старые записи без параметров не дают сетевой доступ и не дают write-доступ; conflicting grants сливаются по пересечению |
| то же | 868–993 | Update без UI сужает grants по новому manifest; `selected → all` без сохранённого выбора ставит пустой selected-chat scope; смена издателя очищает старые grants и требует повторной выдачи |
| то же | 1060–1143, 2478–2518 | Core `grant()` ограничивает stale решения прежними портами/режимом/чатами, если нет соответствующего явного маркера; revocation сохраняется; rollback после смены издателя не возвращает grants нового издателя |
| `plugins_host/src/fgpl/permissions.h`, `manager.h` | `GrantDecision`, `StoredGrant`, `Record` | В решении добавлены параметры портов, folder write и неперсистентные `approvedScopes`; сохранены publisher context для pending update/rollback |
| `SourceFiles/ayu/features/plugins/plugins_ui.cpp` | 2139–2185, 3372–3725 | Новые права и отозванные права по умолчанию выключены, включая required; расширение портов/write требует отдельного unchecked подтверждения; расширение chat scope по умолчанию остаётся selected |
| `SourceFiles/ayu/ui/boxes/plugin_install_box.cpp` | 189–228, 374–405 | Передача актуальных параметров в редактор; при смене издателя прежний grant не подставляется и все права показываются как новые |
| `plugins_host/src/fgpl/dev_runner.cpp` | 601–650, 921–940 | Developer runner передаёт параметрические решения; core всё равно ограничивает прежние approvals при повторной выдаче |
| `Resources/langs/lang.strings` | 9052–9053 | Добавлены строки для явного port/write consent |

Обычный Nagram не содержит plugin permission model; в Nagram XF checkout есть
только вызовы plugin UI, реализация отсутствует. В Extraless найдена отдельная
Android-модель с fail-closed grants у capability-вызовов, но без портов и
folder-mode. Перенесены только принципы, код не копировался.

## Проверки

| Проверка | Результат |
|---|---|
| `./tools/plugin-tests/run.sh` | **PASS**, 9 проверок: параметрический consent, портовые пересечения, folder read/write, невалидные диапазоны; `evidence/plugin-permissions-tests.log` |
| `c++ -std=c++20 -fsyntax-only` для `permissions.cpp`, `manager.cpp`, `dev_runner.cpp` | **PASS** |
| `git diff --check` | **PASS** |
| Синтаксическая проверка `test_install.cpp`, `test_manager.cpp`, `test_manifest.cpp` | **BLOCKED**: `Telegram/plugins_host/tests/wat_module.h:5: fatal error: wasmtime.hh: No such file or directory`; вывод — `evidence/plugin-host-test-compile.log` |
| UI runtime / app build | **OPEN**: не запускались; сборку запрещает `upstream/AGENTS.md` |

## Границы и открытые пункты

- В текущем `PermissionRequest` / `GrantDecision` / `Grants` нет host allowlist
  для `net.https`; broker сейчас разрешает публичные URL без списка разрешённых
  хостов (`plugins_host/src/fgpl/broker.cpp:1551–1628`). Новый allowlist не
  вводился, поскольку это изменение модели permissions, а не параметра
  существующего grant. Требование host allowlist остаётся **OPEN / N/A для
  текущей схемы**.
- Менеджерские regression tests добавлены, но не исполнены без Wasmtime headers;
  acceptance `manager/IPC` остаётся **OPEN** до запуска полного
  `plugins_host` test target.
- UI flow проверен по исходнику, но без app build и ручного UI прогонов; пункт
  acceptance `UI paths` остаётся **OPEN**.
- Сохранённые legacy grants без `ports` fail closed; legacy `net.local` и
  folder write потребуют повторного решения пользователя. Автоматического
  расширения из текущего manifest нет.
