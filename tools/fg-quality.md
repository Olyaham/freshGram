# FreshGram standalone quality gate

`fg-quality.sh` builds only `ayu_migration` and `crypto_migrations` standalone
CMake suites, then runs the three Node-based bot-webview-shell suites. It does
not configure or build Telegram Desktop and does not open a profile or `tdata`.
Each invocation gets a new output directory outside the checkout.

```sh
tools/fg-quality.sh pr
tools/fg-quality.sh plain
tools/fg-quality.sh asan
tools/fg-quality.sh tsan-smoke
tools/fg-quality.sh coverage
```

`pr` runs separate plain and ASan+UBSan builds (including LeakSanitizer
canaries), then the Node suites and their checked-in deterministic regression
corpus. A sanitizer-positive canary is disposable and exists only in the
external artifact directory. Compile and link commands are inspected to ensure
the selected test targets actually carry their requested instrumentation.

Each run records the source SHA, working-tree status, tool versions, stdout,
stderr, `compile_commands.json`, CTest JUnit, and (for coverage) LLVM reports
under `${FG_QUALITY_OUT:-${TMPDIR:-/tmp}/opencode/fg-quality}`. Failed
stateful tests print minimized `FG_TRACE` commands into
`minimized-traces.txt` for deterministic replay.

The PR workflow pins an Ubuntu 24.04 amd64 image digest and a dated Ubuntu
package snapshot, plus Clang 18.1.3, CMake 3.28.3, Ninja 1.11.1, Python 3.12.3,
and Node 26.13.1. It checks that checkout `HEAD` equals `GITHUB_SHA` and stores
the image, package versions, and source SHA with the test artifacts.

## Not implemented or proven by these suites

- `tsan-smoke` validates the local TSan runtime with a positive canary and
  instruments the existing sequential migration tests. It is not the nightly
  concurrent VFS/queue/IPC/delayed-callback workload and proves no race freedom.
- There are no production-linked FuzzTest/libFuzzer targets or Mull mutation
  setup here. Those modes remain unsupported until suitable production-path
  targets, seeds, and an exact Mull/Clang ABI are available.
- Current fixtures do not provide end-to-end history/restore or async IPC/PFS
  fault-injection coverage. The existing helper/state-contract checks must not
  be reported as those tests.
- A clean sanitizer or coverage run does not resolve migration correctness
  blockers or establish full-account snapshot migration. Track those separately.

Do not mark unsupported modes green. Record the exact command, compiler/runtime
versions, test counts, artifact path, failures, and any unavailable dependency
in the verification report.
