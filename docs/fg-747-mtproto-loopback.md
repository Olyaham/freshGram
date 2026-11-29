# FreshGram 7.4.7: isolated Desktop loopback regressions

The smoke uses the production Desktop `MTP::Instance` and TCP transport with a
synthetic 256-byte auth key. The pinned upstream Rust test server answers
`help.getNearestDc`; the test checks the decoded TL result, immediate
cancel-callback suppression, a `restart(dc)` followed by a second successful
RPC, and at least two server-accepted TCP connections. Server evidence
separately counts the two handled `help.getNearestDc` API calls; its generic
`executions` metric is only for the server's tagged engine-test calls.

This is a narrow transport/session smoke, not a full account/login emulator or
MTProto fault campaign. It does not establish delivery guarantees for
operations that Telegram does not deduplicate.

## Server provenance and license

- Upstream: `https://github.com/TelegramMessenger/mtproto-engine`
- Source SHA: `39ca2bc4f531202babfa572d5012ff7b37075c48`
- Rust workspace lockfile: upstream `Cargo.lock`; build with `--locked`
- Workspace metadata: `GPL-2.0-or-later`; the checkout includes the GPL
  Version 2 license text.
- `tools/fg-mtproto-testserver-clock-offset.patch` adds a CLI option for the
  server's existing clock-offset setting and a counter for the API calls this
  scenario makes. The runner uses `+30s` because
  Desktop binds temporary keys with a 30-second expiry grace; this keeps the
  pinned server's five-second skew check while modeling that production path.
  No server handshake, encryption, or RPC behavior is changed.
- The Rust server remains a separate test-only process. It is not copied into
  the FreshGram tree, linked into Desktop, or included in a release binary.
- The smoke uses existing `help.getNearestDc` support; it does not modify or
  treat the Rust implementation as an oracle for Desktop internals.

Build/download the pinned server outside the network-isolated test:

```sh
git -C /tmp/opencode/mtproto-engine-audit rev-parse HEAD
git -C /tmp/opencode/mtproto-engine-audit apply \
  <FreshGram-worktree>/tools/fg-mtproto-testserver-clock-offset.patch
rustc --version
CARGO_TARGET_DIR=/home/chechulin/.cache/opencode-mtproto-engine-target-39ca2bc \
  cargo build --locked \
  --manifest-path /tmp/opencode/mtproto-engine-audit/Cargo.toml \
  -p mtproto-testserver --bin mtproto-testserver
```

The checkout must report the pinned SHA above. The workspace declares Rust
1.96.1; record the actual toolchain used with the test evidence. Apply the
patch once to a clean checkout before building.

## Run

After building the authorized Debug Desktop binary, run:

```sh
tools/fg-mtproto-loopback-smoke.py \
  --client /absolute/path/to/Telegram \
  --server /home/chechulin/.cache/opencode-mtproto-engine-target-39ca2bc/debug/mtproto-testserver \
  --server-source /tmp/opencode/mtproto-engine-audit
```

The runner creates a fresh `/tmp/opencode/fg-mtproto-loopback/run.*` directory
outside Git, starts Xvfb with TCP listening disabled, and runs both the client
and server inside `bwrap --unshare-net`. It verifies that the isolated
namespace has only `lo` and no routes, starts the server on an ephemeral IPv4
loopback port, and passes a synthetic key only through the two process
environments/arguments. The server's public test RSA key is passed to the
synthetic MTProto fixtures because it differs from Telegram Desktop's built-in
Test-DC key; each test instance adds it before startup, and the private key
remains in the pinned server-side test fixture and is never sent to Desktop.
That server accepts `req_pq_multi`, while Desktop's TCP preflight uses the
legacy `req_pq`. In Debug builds only, the MTProto smoke sets an explicit
test-only flag that bypasses that preflight only for a direct, proxy-free
`127.0.0.1` Test-environment connection; the real obfuscated TCP transport,
auth-key exchange, and encrypted RPC remain exercised. Release builds do not
contain this bypass. The MTProto Desktop scenario independently refuses
non-numeric/non-loopback endpoints and enabled proxies, disables a
process-local `System` proxy setting, and overwrites the test config to contain
only DC 2 at `127.0.0.1`. It accepts only the fixed deterministic synthetic
key produced by the runner.
The runner refuses a server checkout whose Git HEAD differs from the pin,
requires the clock-offset patch, verifies the lockfile/license metadata, and
records the source, patch, lockfile, toolchain, license, server offset, and
binary hashes in the external evidence directory.

The client uses `-testagent -workdir <fresh-temp-dir>` and a disposable
`testing` marker. It does not open the normal user profile. Build dependency
downloads must happen before running this command; no network egress is
available to either test process.

Evidence is kept outside Git in the printed run directory: client stdout and
stderr, the test-agent `test_log.txt`, network namespace readings, sanitized
server stats, and binary hashes. The raw synthetic key and server readiness
line are not written to evidence.

## History UI regression

The same runner can launch the History context-menu regression against an
isolated synthetic `MTP::Environment::Test` account, with its only configured
datacenter pinned to the runner's IPv4 loopback port:

```sh
tools/fg-mtproto-loopback-smoke.py \
  --scenario history-ui \
  --client /absolute/path/to/Telegram \
  --server /home/chechulin/.cache/opencode-mtproto-engine-target-39ca2bc/debug/mtproto-testserver \
  --server-source /tmp/opencode/mtproto-engine-audit
```

It requires the synthetic session and Saved Messages history to pass, the
chat-list menu self-test to run, and the scenario to finish with zero failures.
The sandbox still has no non-loopback interface or route; all profile data and
the synthetic account are disposable.
