# External bot webview shell tests

The Linux mini-app shell is a tiny HTML/CSS/JS document
(`Telegram/Resources/bot_webview_shell_html/`) hosted by WebKitGTK. These
tests exercise the document without WebKit or the rest of Telegram Desktop.

- `contract.test.mjs` checks the static DOM/CSS/JS contract: every element
  `page.js` looks up exists in `body.html`, every id selector in `page.css`
  exists in the markup, the FreshGram disclosure/backdrop/blocker chrome is
  present, the blocker stays above the menu, and the native side still sends
  the methods `page.js` implements.
- `page_behavior.test.mjs` evaluates the real `page.js` against a small fake
  DOM (`shell_fixture.mjs`) and covers token gating, metrics and contrast
  colours, chrome/badge state, the menu and blocker lifecycle, button layouts
  and icons, fullscreen, move/resize pointer payloads, ripples, frame
  messaging, same-origin filtering, reload fallback, and viewport reporting.
- `page_sequence.test.mjs` generates seeded stateful menu and iframe sequences,
  checks invariants after every transition, shrinks failures, and replays
  suite-tagged traces (`suite`, `seed`, `commands`) with `FG_TRACE`.
  `page_sequence.regressions.json` is the checked-in WEB-01/02 corpus.
  `FG_SEED`, `FG_CASES`, and `FG_STEPS` control the random seed and budget.

`jsdom` is intentionally not required: the fixture implements only the DOM
surface the shell uses, so the suite also runs in the minimal build image.

## Running

```sh
cmake -S Telegram/SourceFiles/test/bot_webview_shell -B /tmp/bot-webview-shell
ctest --test-dir /tmp/bot-webview-shell --output-on-failure
```

`FG_SHELL_DIR` overrides the shell resource directory for the behaviour test.
