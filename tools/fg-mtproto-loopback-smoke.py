#!/usr/bin/env python3
"""Run isolated Desktop test-agent scenarios against a pinned loopback server."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import selectors
import shutil
import signal
import subprocess
import sys
import tempfile
from pathlib import Path


PINNED_UPSTREAM = "39ca2bc4f531202babfa572d5012ff7b37075c48"
ARTIFACT_ROOT = Path("/tmp/opencode/fg-mtproto-loopback")
SERVER_CLOCK_OFFSET_SECONDS = 30


def wait_line(process: subprocess.Popen[str], timeout: float) -> str:
    if process.stdout is None:
        raise RuntimeError("server stdout is unavailable")
    selector = selectors.DefaultSelector()
    selector.register(process.stdout, selectors.EVENT_READ)
    try:
        if not selector.select(timeout):
            raise RuntimeError("timed out waiting for test-server readiness or stats")
        line = process.stdout.readline()
    finally:
        selector.close()
    if not line:
        raise RuntimeError("test server exited before writing its readiness/stats line")
    return line.rstrip("\r\n")


def stop_process(process: subprocess.Popen[str] | None) -> None:
    if process is None or process.poll() is not None:
        return
    if process.stdin:
        try:
            process.stdin.write("quit\n")
            process.stdin.flush()
        except BrokenPipeError:
            pass
    try:
        process.wait(timeout=5)
    except subprocess.TimeoutExpired:
        process.terminate()
        try:
            process.wait(timeout=3)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()


def no_proxy_environment() -> dict[str, str]:
    result = os.environ.copy()
    for name in (
        "http_proxy",
        "https_proxy",
        "all_proxy",
        "HTTP_PROXY",
        "HTTPS_PROXY",
        "ALL_PROXY",
    ):
        result.pop(name, None)
    return result


def verify_loopback_namespace(run_dir: Path) -> None:
    ip = shutil.which("ip")
    if not ip:
        raise RuntimeError("the ip utility is required to verify network isolation")
    links = subprocess.run(
        [ip, "-brief", "address", "show"],
        check=True,
        text=True,
        capture_output=True,
    ).stdout
    routes = subprocess.run(
        [ip, "route", "show"],
        check=True,
        text=True,
        capture_output=True,
    ).stdout
    interfaces = [line.split()[0] for line in links.splitlines() if line.split()]
    if interfaces != ["lo"]:
        raise RuntimeError(f"network namespace has unexpected interfaces: {interfaces}")
    if routes.strip():
        raise RuntimeError(f"network namespace has unexpected routes: {routes.strip()}")
    (run_dir / "network-isolation.txt").write_text(
        "bwrap --unshare-net\n"
        f"interfaces:\n{links}"
        f"routes:\n{routes or '(none)'}"
        "external networking: no non-loopback interface or route\n",
        encoding="utf-8",
    )


def run_inside(args: argparse.Namespace, run_dir: Path) -> int:
    verify_loopback_namespace(run_dir)
    client = Path(args.client).resolve()
    server_binary = Path(args.server).resolve()
    if not client.is_file() or not os.access(client, os.X_OK):
        raise RuntimeError(f"Desktop client is not executable: {client}")
    if not server_binary.is_file() or not os.access(server_binary, os.X_OK):
        raise RuntimeError(f"MTProto test server is not executable: {server_binary}")

    work = run_dir / "work"
    evidence = run_dir / "evidence"
    for directory in (
        work / "tdata",
        evidence,
        run_dir / "home",
        run_dir / "home" / ".config",
        run_dir / "home" / ".cache",
        run_dir / "runtime",
        run_dir / "tmp",
    ):
        directory.mkdir(parents=True, exist_ok=True)
    (run_dir / "runtime").chmod(0o700)
    (work / "testing").touch()

    # A fixed synthetic 256-byte key is shared only by these two local test
    # processes; it is never copied to the source tree or written to evidence.
    key = bytes((index * 73 + 19) & 0xFF for index in range(256))
    key_hex = key.hex()
    server_stderr_path = run_dir / "server.stderr.log"
    server_stderr = server_stderr_path.open("w", encoding="utf-8")
    server: subprocess.Popen[str] | None = None
    try:
        server = subprocess.Popen(
            [
                str(server_binary),
                "--api",
                "--key-hex",
                key_hex,
                "--clock-offset-seconds",
                str(SERVER_CLOCK_OFFSET_SECONDS),
            ],
            cwd=run_dir,
            env={
                **no_proxy_environment(),
                "HOME": str(run_dir / "home"),
                "TMPDIR": str(run_dir / "tmp"),
            },
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=server_stderr,
            text=True,
            bufsize=1,
        )
        readiness = json.loads(wait_line(server, 10))
        public_key_pem = readiness.get("public_key_pem", "")
        if not public_key_pem.startswith("-----BEGIN RSA PUBLIC KEY-----"):
            raise RuntimeError("test server did not provide its synthetic RSA public key")
        address = readiness.get("address", "")
        host, separator, port_text = address.rpartition(":")
        if not separator or host != "127.0.0.1":
            raise RuntimeError("test server did not bind an IPv4 loopback address")
        port = int(port_text)
        if not 1 <= port <= 65535:
            raise RuntimeError("test server reported an invalid ephemeral port")
        if readiness.get("key_hex") != key_hex:
            raise RuntimeError("test server did not accept the synthetic key")
        (run_dir / "server-readiness.json").write_text(
            json.dumps({"address": address, "dc": 2, "key": "synthetic/not-recorded"}),
            encoding="utf-8",
        )

        env = no_proxy_environment()
        env.update(
            {
                "DISPLAY": os.environ["DISPLAY"],
                "HOME": str(run_dir / "home"),
                "XDG_CONFIG_HOME": str(run_dir / "home" / ".config"),
                "XDG_CACHE_HOME": str(run_dir / "home" / ".cache"),
                "XDG_RUNTIME_DIR": str(run_dir / "runtime"),
                "TMPDIR": str(run_dir / "tmp"),
                "TDESKTOP_TEST_EVIDENCE_DIR": str(evidence),
                "TDESKTOP_TEST_WATCHDOG": "120",
            }
        )
        if args.scenario == "mtproto":
            env.update(
                {
                    "TDESKTOP_TEST_MTP_LOOPBACK_SMOKE": "1",
                    "TDESKTOP_TEST_MTP_ENDPOINT": f"127.0.0.1:{port}",
                    "TDESKTOP_TEST_MTP_KEY_HEX": key_hex,
                    "TDESKTOP_TEST_MTP_RSA_KEY_PEM": public_key_pem,
                    "TDESKTOP_TEST_MTP_SKIP_TCP_PROBE": "1",
                }
            )
        else:
            env.update(
                {
                    "TDESKTOP_TEST_FRESH_HISTORY_MENU": "loopback-synthetic",
                    "TDESKTOP_TEST_FRESH_HISTORY_ENDPOINT": f"127.0.0.1:{port}",
                    "TDESKTOP_TEST_MTP_RSA_KEY_PEM": public_key_pem,
                }
            )
        client_stdout = (run_dir / "client.stdout.log").open("w", encoding="utf-8")
        client_stderr = (run_dir / "client.stderr.log").open("w", encoding="utf-8")
        client_process = subprocess.Popen(
            [str(client), "-testagent", "-workdir", str(work)],
            cwd=work,
            env=env,
            stdout=client_stdout,
            stderr=client_stderr,
            start_new_session=True,
        )
        try:
            client_code = client_process.wait(timeout=90)
        except subprocess.TimeoutExpired:
            os.killpg(client_process.pid, signal.SIGKILL)
            client_process.wait()
            raise RuntimeError("Desktop test-agent exceeded its 90-second bound")
        finally:
            client_stdout.close()
            client_stderr.close()
        if client_code != 0:
            raise RuntimeError(f"Desktop test-agent exited with status {client_code}")

        log_path = evidence / "test_log.txt"
        if not log_path.is_file():
            raise RuntimeError("Desktop test-agent did not produce test_evidence/test_log.txt")
        test_log = log_path.read_text(encoding="utf-8", errors="replace")
        if server.stdin is None:
            raise RuntimeError("test server stdin is unavailable for stats")
        server.stdin.write("stats\n")
        server.stdin.flush()
        stats = json.loads(wait_line(server, 5))
        (run_dir / "server-stats.json").write_text(
            json.dumps(stats, indent=2, sort_keys=True) + "\n",
            encoding="utf-8",
        )
        expected = (
            (
                "TEST_RESULT: PASS: synthetic MTProto RPC returned the server's nearest-DC result",
                "TEST_RESULT: PASS: cancel removes the request callback before a loopback reply can call it",
                "TEST_RESULT: PASS: restarted Desktop MTProto session reconnects and completes the RPC once",
                "TEST_COMPLETE",
            )
            if args.scenario == "mtproto"
            else (
                "TEST_RESULT: PASS: the synthetic Test session is shown by the primary window and Saved Messages history is ready",
                "TEST_STEP: chat-list menu self-test: capture the baseline and keep the window from marking read",
                "TEST_COMPLETE",
            )
        )
        missing = [
            marker for marker in expected if test_log.count(marker) != 1
        ]
        bad_results = [
            line
            for line in test_log.splitlines()
            if line.startswith("TEST_RESULT: FAIL:")
            or line.startswith("TEST_RESULT: N/A:")
            or line.startswith("SCENARIO_RESULT: FAIL")
        ]
        if bad_results:
            raise RuntimeError(
                f"Desktop test-agent reported failed or skipped stages: {bad_results}"
            )
        if missing:
            raise RuntimeError(
                f"Desktop test-agent omitted or duplicated required results: {missing}"
            )
        if args.scenario == "history-ui":
            scenario_results = [
                line
                for line in test_log.splitlines()
                if line.startswith("SCENARIO_RESULT:")
            ]
            if scenario_results != ["SCENARIO_RESULT: PASS (failures: 0)"]:
                raise RuntimeError(
                    "History UI scenario did not finish with zero failures: "
                    f"{scenario_results}"
                )

        if args.scenario == "mtproto":
            required_stats = {
                "connections": 2,
                "handshakes": 1,
                "binds": 1,
                "init_connections": 2,
                "help_get_nearest_dc_calls": 2,
            }
            missing_stats = {
                key: {"minimum": minimum, "actual": stats.get(key, 0)}
                for key, minimum in required_stats.items()
                if int(stats.get(key, 0)) < minimum
            }
            if missing_stats or stats.get("bind_failures"):
                raise RuntimeError(
                    "Desktop MTProto server-side handshake/bind/RPC evidence "
                    f"is incomplete: {missing_stats}; bind_failures="
                    f"{stats.get('bind_failures')}"
                )
        summary = (
            "PASS: synthetic encrypted MTProto RPC, cancellation callback suppression, "
            "and restart/reconnect\n"
            if args.scenario == "mtproto"
            else "PASS: synthetic Test-account History UI regression\n"
        )
        (run_dir / "smoke-summary.txt").write_text(
            summary
            + f"Server connections: {stats['connections']}\n"
            + (
                f"Server handshakes/binds/initConnection: "
                f"{stats['handshakes']}/{stats['binds']}/{stats['init_connections']}\n"
                f"Server help.getNearestDc executions: "
                f"{stats['help_get_nearest_dc_calls']}\n"
                if args.scenario == "mtproto"
                else ""
            )
            + "Endpoint: IPv4 loopback only; external networking disabled\n"
            + "Profile: fresh temporary workdir with testing marker\n",
            encoding="utf-8",
        )
        print(f"PASS: Desktop {args.scenario} scenario; evidence: {run_dir}")
        return 0
    finally:
        stop_process(server)
        server_stderr.close()


def run_xvfb(run_dir: Path) -> tuple[subprocess.Popen[str], str, object]:
    executable = shutil.which("Xvfb")
    if not executable:
        raise RuntimeError("Xvfb is required for the Desktop test-agent")
    stderr_path = run_dir / "xvfb.stderr.log"
    stderr = stderr_path.open("w", encoding="utf-8")
    process = subprocess.Popen(
        [
            executable,
            "-displayfd",
            "1",
            "-nolisten",
            "tcp",
            "-ac",
            "-screen",
            "0",
            "1280x800x24",
        ],
        stdin=subprocess.DEVNULL,
        stdout=subprocess.PIPE,
        stderr=stderr,
        text=True,
        bufsize=1,
    )
    if process.stdout is None:
        raise RuntimeError("Xvfb display-number pipe is unavailable")
    selector = selectors.DefaultSelector()
    selector.register(process.stdout, selectors.EVENT_READ)
    try:
        if not selector.select(5):
            raise RuntimeError("Xvfb did not become ready within five seconds")
        display_number = process.stdout.readline().strip()
    finally:
        selector.close()
    if not display_number.isdecimal():
        process.terminate()
        process.wait(timeout=3)
        raise RuntimeError("Xvfb returned an invalid display number")
    return process, f":{display_number}", stderr


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--client", required=True, help="absolute path to Debug Telegram binary")
    parser.add_argument("--server", required=True, help="pinned mtproto-testserver binary")
    parser.add_argument(
        "--scenario",
        choices=("mtproto", "history-ui"),
        default="mtproto",
        help="which isolated test-agent scenario to run",
    )
    parser.add_argument(
        "--server-source",
        default="/tmp/opencode/mtproto-engine-audit",
        help="checkout used to build the pinned upstream server",
    )
    parser.add_argument(
        "--artifacts",
        default=str(ARTIFACT_ROOT),
        help=f"evidence directory outside the Git worktree (default: {ARTIFACT_ROOT})",
    )
    parser.add_argument("--inside", action="store_true", help=argparse.SUPPRESS)
    args = parser.parse_args()
    client = Path(args.client).resolve()
    server = Path(args.server).resolve()

    if args.inside:
        return run_inside(args, Path(args.artifacts).resolve())

    if not shutil.which("bwrap"):
        raise RuntimeError("bubblewrap is required to enforce network-namespace isolation")
    if not client.is_file() or not server.is_file():
        raise RuntimeError("both --client and --server must name existing binaries")
    server_source = Path(args.server_source).resolve()
    source_sha = subprocess.run(
        ["git", "-C", str(server_source), "rev-parse", "HEAD"],
        check=True,
        text=True,
        capture_output=True,
    ).stdout.strip()
    if source_sha != PINNED_UPSTREAM:
        raise RuntimeError(
            f"test-server source must be pinned at {PINNED_UPSTREAM}, found {source_sha}"
        )
    server_cli = server_source / "crates/mtproto-testserver/src/bin/mtproto-testserver.rs"
    if "--clock-offset-seconds" not in server_cli.read_text(encoding="utf-8"):
        raise RuntimeError(
            "apply tools/fg-mtproto-testserver-clock-offset.patch to the pinned test server before building"
        )
    lockfile = server_source / "Cargo.lock"
    license_file = server_source / "LICENSE"
    manifest = (server_source / "Cargo.toml").read_text(encoding="utf-8")
    license_text = license_file.read_text(encoding="utf-8")
    if not lockfile.is_file() or "license = \"GPL-2.0-or-later\"" not in manifest:
        raise RuntimeError("pinned test-server lockfile or GPL-2.0-or-later metadata is missing")
    if "GNU GENERAL PUBLIC LICENSE" not in license_text:
        raise RuntimeError("pinned test-server GPL license text is missing")
    rustc_version = subprocess.run(
        ["rustc", "-vV"],
        check=True,
        text=True,
        capture_output=True,
    ).stdout.strip()
    cargo_version = subprocess.run(
        ["cargo", "--version"],
        check=True,
        text=True,
        capture_output=True,
    ).stdout.strip()

    if Path(args.artifacts).resolve() == Path("/"):
        raise RuntimeError("refusing to use the filesystem root for test evidence")

    root_parent = Path(args.artifacts).resolve()
    repo_root = Path(
        subprocess.run(
            ["git", "-C", str(Path(__file__).resolve().parent.parent), "rev-parse", "--show-toplevel"],
            check=True,
            text=True,
            capture_output=True,
        ).stdout.strip()
    ).resolve()
    if root_parent == repo_root or repo_root in root_parent.parents:
        raise RuntimeError("smoke artifacts must be outside the Git worktree")
    root_parent.mkdir(parents=True, exist_ok=True)
    run_dir = Path(tempfile.mkdtemp(prefix="run.", dir=root_parent)).resolve()
    (run_dir / "tmp").mkdir()
    script = Path(__file__).resolve()
    (run_dir / "driver.py").write_bytes(script.read_bytes())
    (run_dir / "mtproto-testserver").write_bytes(server.read_bytes())
    (run_dir / "mtproto-testserver").chmod(0o755)
    (run_dir / "source-provenance.txt").write_text(
        f"Upstream: https://github.com/TelegramMessenger/mtproto-engine\n"
        f"Pinned source SHA: {PINNED_UPSTREAM}\n"
        f"Cargo.lock SHA256: {hashlib.sha256(lockfile.read_bytes()).hexdigest()}\n"
        f"Rust toolchain:\n{rustc_version}\n"
        f"Cargo: {cargo_version}\n"
        f"Workspace license: GPL-2.0-or-later (LICENSE verified)\n"
        f"Local clock-offset patch SHA256: "
        f"{hashlib.sha256((script.parent / 'fg-mtproto-testserver-clock-offset.patch').read_bytes()).hexdigest()}\n"
        f"Test-server clock offset: +{SERVER_CLOCK_OFFSET_SECONDS} seconds\n"
        f"Test server binary SHA256: "
        f"{hashlib.sha256(server.read_bytes()).hexdigest()}\n"
        f"Desktop binary SHA256: {hashlib.sha256(client.read_bytes()).hexdigest()}\n",
        encoding="utf-8",
    )

    xvfb, display, xvfb_stderr = run_xvfb(run_dir)
    sandbox = [
        shutil.which("bwrap") or "bwrap",
        "--die-with-parent",
        "--unshare-net",
        "--ro-bind",
        "/",
        "/",
        "--dev-bind",
        "/dev",
        "/dev",
        "--proc",
        "/proc",
        "--bind",
        str(run_dir),
        "/run",
        "--chdir",
        "/run",
        "--setenv",
        "DISPLAY",
        display,
        "--",
        sys.executable,
        "/run/driver.py",
        "--client",
        str(client),
         "--server",
        "/run/mtproto-testserver",
        "--scenario",
        args.scenario,
        "--artifacts",
        "/run",
        "--inside",
    ]
    outer_env = no_proxy_environment()
    try:
        result = subprocess.run(
            sandbox,
            cwd=run_dir,
            env=outer_env,
            timeout=120,
            check=False,
        )
        if result.returncode:
            print(
                f"BLOCKED/FAIL: isolated smoke exited {result.returncode}; evidence: {run_dir}",
                file=sys.stderr,
            )
        return result.returncode
    finally:
        if xvfb.poll() is None:
            xvfb.terminate()
            try:
                xvfb.wait(timeout=3)
            except subprocess.TimeoutExpired:
                xvfb.kill()
                xvfb.wait()
        xvfb_stderr.close()


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except Exception as error:
        print(f"FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
