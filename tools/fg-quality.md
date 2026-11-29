# FreshGram standalone quality gates

All C++ suites use synthetic in-memory or temporary databases and synthetic
keys. They do not read profile data, `tdata`, or real keys, and none of these
commands builds the full Telegram client.

## Required PR gates

`tools/fg-quality.sh pr` runs the plain and ASan/UBSan/LSan C++ suites, positive
sanitizer canaries, and the Node contracts. The required PR workflow also runs
`tools/fg-quality.sh coverage` to enforce QG-04. `plain`, `asan`, and `coverage`
run one profile each.

The script enforces the following review gates:

| Gate | Enforcement |
| --- | --- |
| QG-01: SQLite metadata failures | Metadata helpers return typed success/error results; denied/interrupted metadata queries are tested as errors, not absence. |
| QG-02: migration state and rollback | Non-empty unversioned databases fail closed. The synthetic state-machine suite injects failures after schema-sync, V3, V4, final schema-sync, and at commit, then closes/reopens SQLite and checks rollback. Production `ayu_database.cpp` wiring remains outside the standalone build. |
| QG-03: executable/test evidence | The script parses compile and link commands for the expected sanitizer/profile flags, checks exact JUnit case counts, rejects failure/error/skip nodes, and records the environment and commands. |
| QG-04: critical-file coverage | `coverage` enforces per-file line, branch, and function floors for the migration helpers; missing LCOV records or missing branch data fail the gate. These are targeted floors, not whole-client coverage. |

## Extended gates

The scheduled/manual `.github/workflows/fg-quality-extended.yml` runs:

- `tools/fg-quality.sh tsan`: TSan canary plus four concurrent encrypted-VFS
  connections performing 192 synthetic commits, reads, and reopen cycles. This
  does not claim coverage of full-client queues, IPC, or delayed callbacks.
- `tools/fg-quality.sh fuzz`: a production-linked libFuzzer target for message
  envelope decoding, message-row extra parsing, migration preflight, and legacy
  database copy. It uses ASan/UBSan, a temporary synthetic SQLite schema, and
  synthetic local keys. The CI campaign runs for one hour and retains corpus,
  logs, and crash artifacts.
- `tools/fg-quality.sh mull`: Mull 0.36.0 with the Clang-matched plugin,
  restricted to the migration/metadata production sources and excluding test
  files. The current mutation-score floor is 50%; the report and source/tool
  versions are retained.

The migration state-machine tests are deterministic C++ fault-injection tests;
they do not simulate power loss or prove the uncompiled full-client call site.
Full snapshot/account migration, asynchronous IPC/PFS restart behavior, and the
pinned GitHub Actions environment remain separate verification obligations.

## Local commands and evidence

```sh
tools/fg-quality.sh plain
tools/fg-quality.sh pr
tools/fg-quality.sh tsan
tools/fg-quality.sh coverage
tools/fg-quality.sh fuzz
FG_MULL_MIN_SCORE=50 tools/fg-quality.sh mull
```

Runs are written outside the repository under `/tmp/opencode/fg-quality` by
default. Override `FG_QUALITY_OUT` to preserve them elsewhere. `FG_FUZZ_SECONDS`,
`FG_MULL_TIMEOUT_MS`, and `FG_MULL_MIN_SCORE` tune extended campaign duration,
per-mutant timeout, and the blocking mutation-score threshold.
