# Поддержка порта FreshGram и Telegram Desktop

Порт собран merge-коммитом: FreshGram остаётся одной из линий истории, Telegram
Desktop — другой. Не заменяйте это дерево ребейзом или squash-merge: общий предок
позволяет Git распознавать уже перенесённые изменения при следующих обновлениях.
Текущий merge `598e9d6345` соединяет FreshGram `8cadbb96f6` и Telegram Desktop
`fca0d08b68` (7.4.7).

FreshGram-функции в основном находятся в `Telegram/SourceFiles/ayu/`, но часть
интеграции неизбежно находится в коде Telegram. Не предполагайте, что каждый файл
вне `ayu/` можно заменить upstream-версией.

## Следующее обновление Telegram Desktop

Сначала проверьте чистое рабочее дерево, remotes и целевой upstream ref:

```bash
git status --short
git remote -v
git fetch tdesktop dev
```

Если remote ещё не настроен:

```bash
git remote add tdesktop https://github.com/telegramdesktop/tdesktop.git
git fetch tdesktop dev
```

Слейте выбранный upstream commit или ref отдельным merge-коммитом:

```bash
git merge --no-ff tdesktop/dev
```

Для воспроизводимого порта зафиксируйте точный upstream SHA в заметке к работе;
не полагайтесь на изменяемое имя `dev`.

Чтобы Git мог повторно использовать уже разрешённые конфликтные фрагменты,
можно включить локальный `rerere` (без автоматической записи результата в индекс):

```bash
git config rerere.enabled true
git config rerere.autoupdate false
```

## Следующее обновление FreshGram

Сначала выясните, какая ветка содержит нужные downstream-коммиты, затем обновите
`origin` и слейте её в портовую ветку:

```bash
git fetch origin <freshgram-branch>
git merge --no-ff origin/<freshgram-branch>
```

Не переносите пачку downstream-коммитов повторным cherry-pick поверх уже
связанной истории. Если ветки разошлись, сначала проверьте `git merge-base` и
список коммитов с обеих сторон; сохраняйте upstream- и FreshGram-изменения.

## Разрешение конфликтов

Не разрешайте весь merge стратегией `ours`/`theirs` и не копируйте файл целиком
из одной стороны. Для каждого конфликта:

1. Сверьте base и обе версии файла (`git show :1:path`, `:2:path`, `:3:path`),
   а также ближайшие upstream-коммиты, которые затронули этот участок.
2. Сохраните upstream-поведение и примените FreshGram-хуки/логику поверх него;
   при пересекающихся изменениях объедините поведение вручную.
3. Проверьте все конфликтные пути, включая удаления, переименования, ресурсы,
   генераторы и конфигурацию сборки. После разрешения проверьте отсутствие
   маркеров конфликта и незавершённых записей индекса:

   ```bash
   git diff --name-only --diff-filter=U
   git grep -n -E '^(<<<<<<<|=======|>>>>>>>)'
   ```

4. После merge отдельно просмотрите результат относительно каждого родителя:

   ```bash
   git diff --stat HEAD^1 HEAD
   git diff --stat HEAD^2 HEAD
   git diff --check HEAD^1 HEAD
   git diff --check HEAD^2 HEAD
   ```

   Убедитесь, что различия от upstream — это нужные downstream-функции, а не
   потерянные upstream-фиксы.

## Подмодули и vendored-каталоги

Перед обновлением проверьте тип каждого пути через `git ls-tree` и его запись в
`.gitmodules`. В upstream-родителе merge-коммита `Telegram/lib_ui`,
`Telegram/lib_tl` и `Telegram/codegen` являются gitlink-подмодулями, а в этом
порте они намеренно оставлены обычными каталогами с исходниками; соответствующие
записи в `.gitmodules` поэтому не добавляются. `Telegram/lib_icu` также остаётся
обычным каталогом. Не запускайте для этих путей `git submodule update` и не
заменяйте каталог gitlink-ом: это может потерять downstream-изменения.
При каждом обновлении переносите и сверяйте изменения библиотек отдельно с
upstream.

Остальные пути, которые остаются gitlink-ами, обновляйте до commit ID, записанных
в выбранном upstream merge. После этого проверьте `git submodule status` и
конфигурацию `.gitmodules`.

## Проверки после merge

Сверьте `Telegram/build/version`, `Telegram/SourceFiles/core/version.h` и
платформенные метаданные с целевой версией Telegram Desktop. Не меняйте версию
FreshGram в changelog или диапазонах совместимости плагинов только потому, что
изменилась версия Telegram.

Запустите доступные генераторы, проверки touchpoints и тесты, затем выполните
сборку именно из обновлённой портовой ветки. Результаты другой ветки или старого
build-каталога не считаются проверкой порта. Не используйте реальные `tdata`,
ключи или профили для ручных проверок.
