#!/usr/bin/env bash
# Run only FreshGram standalone tests; never build or launch the full client.
set -Eeuo pipefail

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
repo=${FG_REPO:-$(git -C "$script_dir/.." rev-parse --show-toplevel)}
repo=$(cd -- "$repo" && pwd -P)
test_root="$repo/Telegram/SourceFiles/test"

mode=${1:-pr}
case "$mode" in
	pr|plain|asan|tsan|tsan-smoke|coverage|fuzz|mull) ;;
	*)
		echo "Usage: $0 [pr|plain|asan|tsan|tsan-smoke|coverage|fuzz|mull]" >&2
		exit 2
		;;
esac

for suite in ayu_migration crypto_migrations bot_webview_shell; do
	if [[ ! -f "$test_root/$suite/CMakeLists.txt" ]]; then
		echo "Missing standalone suite: $test_root/$suite" >&2
		exit 2
	fi
done

out_base=${FG_QUALITY_OUT:-${TMPDIR:-/tmp}/opencode/fg-quality}
mkdir -p -- "$out_base"
out_base=$(cd -- "$out_base" && pwd -P)
out=$(mktemp -d "$out_base/run.$mode.XXXXXXXX")
mkdir -p "$out/logs"

exec > >(tee "$out/run.log") 2>&1

extract_traces() {
	local destination="$out/minimized-traces.txt"
	: > "$destination"
	find "$out" -type f \( \
		-name '*.stdout.log' \
		-o -name '*.stderr.log' \
		-o -name 'results.xml' \
		-o -name 'run.log' \
	\) \
		-exec grep -hEo "FG_TRACE='[^']+'" {} + >> "$destination" || true
	if [[ ! -s "$destination" ]]; then
		rm -f -- "$destination"
	fi
}

finish() {
	local rc=$?
	if (( rc != 0 )); then
		extract_traces
	fi
	printf 'Exit=%s\nArtifacts=%s\n' "$rc" "$out"
}
trap finish EXIT

CXX=${CXX:-clang++}
NINJA=${NINJA:-ninja}
NODE=${NODE:-node}
CMAKE=${CMAKE:-cmake}
CTEST=${CTEST:-ctest}
PYTHON=${PYTHON:-python3}

for exe in "$CXX" "$NINJA" "$NODE" "$CMAKE" "$CTEST" "$PYTHON" pkg-config; do
	if ! command -v "$exe" >/dev/null 2>&1; then
		echo "Missing required executable: $exe" >&2
		exit 2
	fi
done

cxx_version=$("$CXX" --version | sed -n '1{s/.*clang version \([^ ]*\).*/\1/p;}')
if [[ -z "$cxx_version" ]]; then
	echo "CXX must be Clang (found: $("$CXX" --version | head -1))." >&2
	exit 2
fi
node_version=$("$NODE" --version | sed 's/^v//')
cmake_version=$("$CMAKE" --version | sed -n '1{s/^cmake version //;p;}')
ninja_version=$("$NINJA" --version)
python_version=$("$PYTHON" --version | awk '{print $2}')

check_expected_version() {
	local label=$1
	local actual=$2
	local variable=$3
	local expected=${!variable:-}
	if [[ -n "$expected" && "$actual" != "$expected" ]]; then
		echo "Expected $label $expected, found $actual." >&2
		exit 2
	fi
}

check_expected_version Clang "$cxx_version" FG_EXPECT_CLANG_VERSION
check_expected_version Node "$node_version" FG_EXPECT_NODE_VERSION
check_expected_version CMake "$cmake_version" FG_EXPECT_CMAKE_VERSION
check_expected_version Ninja "$ninja_version" FG_EXPECT_NINJA_VERSION
check_expected_version Python "$python_version" FG_EXPECT_PYTHON_VERSION

record_environment() {
	{
		printf 'Mode: %s\n' "$mode"
		printf 'Repository: %s\n' "$repo"
		printf 'HEAD: %s\n' "$(git -C "$repo" rev-parse HEAD)"
		printf 'Working tree:\n'
		git -C "$repo" status --short --branch
		printf 'Script SHA256: '
		sha256sum "$script_dir/fg-quality.sh"
		printf '\nOS:\n'
		cat /etc/os-release
		printf '\nTool versions:\n'
		printf 'CXX (%s): ' "$(command -v "$CXX")"
		"$CXX" --version | head -1
		"$CMAKE" --version | head -1
		"$CTEST" --version | head -1
		"$NINJA" --version
		"$NODE" --version
		"$PYTHON" --version
		pkg-config --modversion Qt6Core sqlite3 openssl
		if command -v llvm-profdata >/dev/null 2>&1; then
			llvm-profdata --version | sed -n '1,2p'
		fi
		if command -v llvm-cov >/dev/null 2>&1; then
			llvm-cov --version | sed -n '1,2p'
		fi
		if command -v llvm-symbolizer >/dev/null 2>&1; then
			llvm-symbolizer --version | sed -n '1,2p'
		fi
		if command -v mull-runner >/dev/null 2>&1; then
			mull-runner --version | sed -n '1,8p'
		fi
	} | tee "$out/environment.txt"
}

record_environment
export CXX
export ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=1:halt_on_error=1:abort_on_error=1}
export UBSAN_OPTIONS=${UBSAN_OPTIONS:-halt_on_error=1:print_stacktrace=1}
export TSAN_OPTIONS=${TSAN_OPTIONS:-halt_on_error=1}

if command -v llvm-symbolizer >/dev/null 2>&1; then
	export ASAN_SYMBOLIZER_PATH
	ASAN_SYMBOLIZER_PATH=$(command -v llvm-symbolizer)
fi

run_logged() {
	local name=$1
	shift
	"$@" \
		> >(tee "$out/logs/$name.stdout.log") \
		2> >(tee "$out/logs/$name.stderr.log" >&2)
}

verify_commands() {
	local profile=$1
	local suite=$2
	local build=$3
	local commands="$build/ninja-commands.txt"
	"$NINJA" -C "$build" -t commands > "$commands" \
		2> "$out/logs/${profile}.${suite}.commands.stderr.log"
	"$PYTHON" - "$profile" "$suite" "$build/compile_commands.json" "$commands" <<'PY'
import json
import shlex
import sys
from pathlib import Path

profile, suite, compile_path, commands_path = sys.argv[1:]
compilation = json.loads(Path(compile_path).read_text())
commands = Path(commands_path).read_text().splitlines()
if not compilation:
    raise SystemExit("compile_commands.json contains no compile commands")

targets = {
    "ayu_migration": (
        "freshgram_ayu_migration_test",
        "freshgram_ayu_state_contract_test",
    ),
    "crypto_migrations": (
        "crypto_migration_tests",
        "freshgram_backup_restore_test",
        "freshgram_vfs_concurrency_test",
    ),
}[suite]
required = {
    "plain": (),
    "asan": ("-fsanitize=address,undefined", "-fno-sanitize-recover=all"),
    "tsan": ("-fsanitize=thread",),
    "coverage": ("-fprofile-instr-generate", "-fcoverage-mapping"),
}[profile]
link_required = {
    "plain": (),
    "asan": ("-fsanitize=address,undefined",),
    "tsan": ("-fsanitize=thread",),
    "coverage": ("-fprofile-instr-generate",),
}[profile]
forbidden = (
    ("-fsanitize=", "-fprofile-instr-generate", "-fcoverage-mapping")
    if profile == "plain"
    else ()
)

for entry in compilation:
    command = entry.get("command")
    if command is None:
        import shlex
        command = shlex.join(entry["arguments"])
    for flag in required:
        if flag not in command:
            raise SystemExit(f"{profile} compile command missing {flag}: {command}")
    for flag in forbidden:
        if flag in command:
            raise SystemExit(f"plain compile command unexpectedly contains {flag}")

for target in targets:
    matches = []
    for command in commands:
        try:
            argv = shlex.split(command)
        except ValueError:
            continue
        outputs = []
        compile_only = "-c" in argv or "-S" in argv or "-E" in argv
        for index, token in enumerate(argv):
            if token == "-o" and index + 1 < len(argv):
                outputs.append(argv[index + 1])
            elif token.startswith("-o="):
                outputs.append(token[3:])
        # Match the concrete executable output, not any compile command that
        # happens to mention the target and has an object-file -o argument.
        if not compile_only and any(Path(output).name == target for output in outputs):
            matches.append((command, argv))
    if not matches:
        raise SystemExit(f"no executable link command found for output {target}")
    if not any(
        all(flag in command for flag in link_required)
        for command, _ in matches
    ):
        raise SystemExit(
            f"{profile} executable link for {target} missing "
            f"{link_required}: {[command for command, _ in matches]}"
        )
    if profile == "plain" and any(
        any(flag in command for flag in forbidden)
        for command, _ in matches
    ):
        raise SystemExit(f"plain executable link for {target} is instrumented")

print(
    f"Verified {len(compilation)} compile commands and {len(targets)} "
    f"executable link commands: profile={profile}, suite={suite}"
)
PY
}

test_count() {
	local junit=$1
	local expected=$2
	"$PYTHON" - "$junit" "$expected" <<'PY'
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

path, expected = sys.argv[1], int(sys.argv[2])
root = ET.parse(path).getroot()
cases = root.findall(".//testcase")
if len(cases) != expected:
    raise SystemExit(
        f"JUnit test count mismatch: expected {expected}, found {len(cases)}"
    )
failures = root.findall(".//failure") + root.findall(".//error")
if failures:
    raise SystemExit(f"JUnit contains {len(failures)} failure/error nodes")
skipped = root.findall(".//skipped") + [
    case for case in cases
    if not case.findall(".//skipped")
    and case.attrib.get("status", "").lower() in {"skip", "skipped", "notrun"}
]
if skipped:
    raise SystemExit(f"JUnit contains {len(skipped)} skipped/not-run tests")
print(f"JUnit: {len(cases)} tests, 0 failures, 0 skipped: {path}")
Path(path).with_name("test-count.txt").write_text(f"{len(cases)}\n")
PY
}

coverage_gate() {
	local suite=$1
	local lcov=$2
	local report="$3/coverage-gate.txt"
	"$PYTHON" - "$suite" "$lcov" <<'PY' | tee "$report"
import sys
from pathlib import Path

suite, report = sys.argv[1:]
rules = {
    "ayu_migration": {
        "ayu/data/fresh_database_state.h": (90, 65, 90),
        "ayu/fresh_settings_attach.h": (85, 0, 85),
    },
    "crypto_migrations": {
        "ayu/data/fresh_migration_v4.cpp": (78, 55, 90),
        "ayu/data/fresh_legacy_copy.cpp": (58, 38, 75),
        "ayu/data/fresh_database_schema.h": (75, 50, 90),
        "ayu/data/fresh_sqlite_metadata.h": (72, 48, 90),
        "ayu/data/fresh_migration_step.h": (85, 0, 100),
        "ayu/data/fresh_vault.cpp": (38, 25, 55),
        "ayu/secret/secret_vault.cpp": (65, 40, 70),
        "ayu/data/message_rows.cpp": (50, 45, 60),
    },
}
if suite not in rules:
    raise SystemExit(f"no critical coverage policy for suite {suite}")

records = {}
current = None
for raw in Path(report).read_text().splitlines():
    if raw.startswith("SF:"):
        current = raw[3:]
        record = records.setdefault(
            current,
            {"LF": 0, "LH": 0, "BRF": 0, "BRH": 0, "FNF": 0, "FNH": 0},
        )
    elif raw == "end_of_record":
        current = None
    elif current and ":" in raw:
        key, value = raw.split(":", 1)
        if key in {"LF", "LH", "BRF", "BRH", "FNF", "FNH"}:
            record[key] += int(value)

for suffix, (line_min, branch_min, function_min) in rules[suite].items():
    matches = [
        item for path, item in records.items()
        if path.replace("\\", "/").endswith(suffix)
    ]
    if len(matches) != 1:
        raise SystemExit(
            f"coverage gate expected exactly one LCOV record ending in "
            f"{suffix}, found {len(matches)}"
        )
    item = matches[0]
    if not item["LF"]:
        raise SystemExit(f"coverage gate has no executable lines for {suffix}")
    line_pct = 100.0 * item["LH"] / item["LF"]
    function_pct = (
        100.0 * item["FNH"] / item["FNF"]
        if item["FNF"]
        else 0.0
    )
    branch_pct = 100.0 * item["BRH"] / item["BRF"] if item["BRF"] else 0.0
    print(
        f"{suffix}: lines={line_pct:.2f}% (min {line_min}%), "
        f"branches={branch_pct:.2f}% (min {branch_min}%), "
        f"functions={function_pct:.2f}% (min {function_min}%)"
    )
    if (
        line_pct < line_min
        or (branch_min and not item["BRF"])
        or branch_pct < branch_min
        or function_pct < function_min
    ):
        raise SystemExit(f"critical coverage threshold failed for {suffix}")
PY
}

run_canary_case() {
	local binary=$1
	local name=$2
	local expected=$3
	local canary="$out/canary"
	mkdir -p "$canary"
	set +e
	ASAN_OPTIONS=detect_leaks=1:halt_on_error=1:abort_on_error=0 \
	UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
		"$binary" "$name" \
		> "$canary/$name.stdout.log" \
		2> "$canary/$name.stderr.log"
	local rc=$?
	set -e
	if (( rc == 0 )); then
		echo "Sanitizer canary '$name' unexpectedly passed." >&2
		return 1
	fi
	if ! grep -Eq "$expected" "$canary/$name.stderr.log"; then
		echo "Sanitizer canary '$name' failed without expected report '$expected'." >&2
		cat "$canary/$name.stderr.log" >&2
		return 1
	fi
	printf 'PASS sanitizer-positive canary: %s (exit %s)\n' "$name" "$rc"
}

run_asan_canary() {
	if ! command -v llvm-symbolizer >/dev/null 2>&1; then
		echo "Missing llvm-symbolizer required for the ASan gate." >&2
		return 2
	fi
	local canary="$out/canary"
	mkdir -p "$canary"
	cat > "$canary/sanitizer_canary.cpp" <<'CPP'
#include <climits>
#include <cstring>
#include <string_view>

int main(int argc, char **argv) {
	if (argc != 2) {
		return 2;
	}
	const auto mode = std::string_view(argv[1]);
	if (mode == "asan") {
		auto data = new unsigned char[8];
		volatile auto index = std::size_t(8);
		data[index] = 1;
		delete[] data;
	} else if (mode == "ubsan") {
		volatile auto left = INT_MAX;
		volatile auto right = 1;
		volatile auto result = left + right;
		(void)result;
	} else if (mode == "lsan") {
		auto data = new int[32];
		data[0] = 7;
	} else {
		return 2;
	}
	return 0;
}
CPP
	run_logged canary.compile "$CXX" -g -O1 -fno-omit-frame-pointer \
		-fsanitize=address,undefined -fno-sanitize-recover=all \
		"$canary/sanitizer_canary.cpp" -fsanitize=address,undefined \
		-o "$canary/sanitizer_canary"
	run_canary_case "$canary/sanitizer_canary" asan 'heap-buffer-overflow'
	run_canary_case "$canary/sanitizer_canary" ubsan 'runtime error: signed integer overflow'
	run_canary_case "$canary/sanitizer_canary" lsan 'LeakSanitizer: detected memory leaks'
}

run_tsan_canary() {
	local canary="$out/canary"
	mkdir -p "$canary"
	cat > "$canary/tsan_canary.cpp" <<'CPP'
#include <thread>

int main() {
	auto shared = 0;
	auto first = std::thread([&] { shared = 1; });
	auto second = std::thread([&] { shared = 2; });
	first.join();
	second.join();
	return shared;
}
CPP
	run_logged tsan-canary.compile "$CXX" -g -O1 -fno-omit-frame-pointer \
		-fsanitize=thread "$canary/tsan_canary.cpp" -fsanitize=thread \
		-o "$canary/tsan_canary"
	set +e
	TSAN_OPTIONS=halt_on_error=1 "$canary/tsan_canary" \
		> "$canary/tsan.stdout.log" 2> "$canary/tsan.stderr.log"
	local rc=$?
	set -e
	if (( rc == 0 )) || ! grep -Eq 'ThreadSanitizer: data race' "$canary/tsan.stderr.log"; then
		echo "TSan positive canary did not report a data race; runtime is unsupported here." >&2
		cat "$canary/tsan.stderr.log" >&2
		return 1
	fi
	echo "PASS TSan positive canary. This validates runtime instrumentation only."
}

run_cpp_suite() {
	local profile=$1
	local suite=$2
	local tag="$profile.$suite"
	local build="$out/$tag"
	local flags='-g -O1 -fno-omit-frame-pointer -fno-optimize-sibling-calls'
	local link_flags=''
	case "$profile" in
		asan)
			flags+=' -fsanitize=address,undefined -fno-sanitize-recover=all'
			link_flags='-fsanitize=address,undefined'
			;;
		tsan)
			flags+=' -fsanitize=thread'
			link_flags='-fsanitize=thread'
			;;
		coverage)
			flags+=' -fprofile-instr-generate -fcoverage-mapping'
			link_flags='-fprofile-instr-generate'
			;;
	esac
	mkdir -p "$build"
	local -a configure_args=(
		-S "$test_root/$suite" \
		-B "$build" \
		-G Ninja \
		-DCMAKE_BUILD_TYPE=Debug \
		-DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
		-DCMAKE_CXX_COMPILER="$CXX" \
		-DCMAKE_MAKE_PROGRAM="$NINJA" \
		-DCMAKE_CXX_FLAGS_DEBUG="$flags" \
		-DCMAKE_EXE_LINKER_FLAGS="$link_flags" \
		-DCMAKE_SHARED_LINKER_FLAGS="$link_flags"
	)
	if [[ "$suite" == crypto_migrations ]]; then
		configure_args+=(-DPython3_EXECUTABLE="$(command -v "$PYTHON")")
	fi
	run_logged "$tag.configure" "$CMAKE" \
		"${configure_args[@]}"
	run_logged "$tag.build" "$CMAKE" --build "$build" --parallel "${FG_JOBS:-2}" --verbose
	verify_commands "$profile" "$suite" "$build"
	case "$suite" in
		ayu_migration)
			local -a bins=(
				"$build/freshgram_ayu_migration_test"
				"$build/freshgram_ayu_state_contract_test"
			)
			local expected=2
			;;
		crypto_migrations)
			local -a bins=(
				"$build/crypto_migration_tests"
				"$build/freshgram_backup_restore_test"
				"$build/freshgram_vfs_concurrency_test"
			)
			local expected=3
			;;
	esac
	for bin in "${bins[@]}"; do
		if [[ ! -x "$bin" ]]; then
			echo "Missing test executable: $bin" >&2
			return 1
		fi
	done
	if [[ "$profile" == coverage ]]; then
		for tool in llvm-profdata llvm-cov; do
			if ! command -v "$tool" >/dev/null 2>&1; then
				echo "Missing coverage tool: $tool" >&2
				return 2
			fi
			local llvm_version
			llvm_version=$("$tool" --version | sed -n 's/.*LLVM version \([^ ]*\).*/\1/p' | head -1)
			if [[ "$llvm_version" != "$cxx_version" ]]; then
				echo "$tool version $llvm_version does not match Clang $cxx_version." >&2
				return 2
			fi
		done
	fi
	local ctest_args=(
		--test-dir "$build"
		--output-on-failure
		--no-tests=error
		--timeout "${FG_CPP_TIMEOUT:-180}"
		--output-junit "$build/results.xml"
	)
	if [[ "$profile" == coverage ]]; then
		run_logged "$tag.ctest" env \
			LLVM_PROFILE_FILE="$build/%m-%p.profraw" \
			"$CTEST" "${ctest_args[@]}"
	else
		run_logged "$tag.ctest" "$CTEST" "${ctest_args[@]}"
	fi
	test_count "$build/results.xml" "$expected"
	if [[ "$profile" == coverage ]]; then
		local -a raw
		shopt -s nullglob
		raw=("$build"/*.profraw)
		shopt -u nullglob
		if (( ${#raw[@]} == 0 )); then
			echo "No LLVM coverage profiles were produced by $suite." >&2
			return 1
		fi
		run_logged "$tag.coverage.merge" llvm-profdata merge -sparse \
			"${raw[@]}" -o "$build/coverage.profdata"
		local -a objects=()
		local i
		for (( i = 1; i < ${#bins[@]}; ++i )); do
			objects+=(-object "${bins[$i]}")
		done
		llvm-cov report "${bins[0]}" "${objects[@]}" \
			-instr-profile="$build/coverage.profdata" \
			> "$build/coverage.txt" \
			2> "$out/logs/$tag.coverage-report.stderr.log"
		llvm-cov export "${bins[0]}" "${objects[@]}" \
			-instr-profile="$build/coverage.profdata" \
			-format=lcov \
			> "$build/coverage.lcov" \
			2> "$out/logs/$tag.coverage-export.stderr.log"
		cat "$build/coverage.txt"
		coverage_gate "$suite" "$build/coverage.lcov" "$build"
	fi
}

run_js_suite() {
	local build="$out/js"
	mkdir -p "$build"
	run_logged js.configure "$CMAKE" \
		-S "$test_root/bot_webview_shell" \
		-B "$build" \
		-G Ninja \
		-DCMAKE_MAKE_PROGRAM="$NINJA" \
		-DNODE_EXECUTABLE="$(command -v "$NODE")"
	unset FG_TRACE
	run_logged js.ctest env \
		FG_CASES="${FG_CASES:-512}" \
		FG_STEPS="${FG_STEPS:-256}" \
		"$CTEST" \
		--test-dir "$build" \
		--output-on-failure \
		--no-tests=error \
		--timeout "${FG_JS_TIMEOUT:-300}" \
		--output-junit "$build/results.xml"
	test_count "$build/results.xml" 3
}

verify_fuzzer_commands() {
	local build=$1
	local commands="$build/ninja-commands.txt"
	"$NINJA" -C "$build" -t commands > "$commands"
	"$PYTHON" - "$build/compile_commands.json" "$commands" "$build/freshgram_migration_fuzz" <<'PY'
import json
import shlex
import sys
from pathlib import Path

compile_path, commands_path, executable = sys.argv[1:]
compilation = json.loads(Path(compile_path).read_text())
required_compile = "-fsanitize=fuzzer-no-link,address,undefined"
required_link = "-fsanitize=fuzzer,address,undefined"
fuzzer_compilation = []
for entry in compilation:
    command = entry.get("command")
    if command is None:
        command = shlex.join(entry["arguments"])
    if "freshgram_migration_fuzz.dir" not in command:
        continue
    fuzzer_compilation.append(command)
    if required_compile not in command:
        raise SystemExit(f"production fuzz compile missing {required_compile}: {command}")
if not fuzzer_compilation:
    raise SystemExit("compile database contains no migration-fuzzer commands")

link_commands = []
for command in Path(commands_path).read_text().splitlines():
    try:
        argv = shlex.split(command)
    except ValueError:
        continue
    if "-c" in argv:
        continue
    outputs = [
        argv[index + 1]
        for index, token in enumerate(argv[:-1])
        if token == "-o"
    ]
    if any(Path(output).name == Path(executable).name for output in outputs):
        link_commands.append(command)
if len(link_commands) != 1 or required_link not in link_commands[0]:
    raise SystemExit(
        f"expected one ASan/UBSan/libFuzzer executable link, got {link_commands}"
    )
print(
    f"Verified {len(fuzzer_compilation)} production/test compile commands and "
    "the ASan/UBSan/libFuzzer link."
)
PY
}

run_fuzz() {
	local build="$out/fuzz-build"
	local corpus="$out/fuzz-corpus"
	local artifacts="$out/fuzz-artifacts"
	local flags='-g -O1 -fno-omit-frame-pointer -fno-optimize-sibling-calls'
	mkdir -p "$build" "$corpus" "$artifacts"
	"$PYTHON" - "$corpus/seed" <<'PY'
import sys
from pathlib import Path
Path(sys.argv[1]).write_bytes(b"\x00")
PY
	cp -a -- "$test_root/crypto_migrations/corpus/." "$corpus/"
	run_logged fuzz.configure "$CMAKE" \
		-S "$test_root/crypto_migrations" \
		-B "$build" \
		-G Ninja \
		-DCMAKE_BUILD_TYPE=Debug \
		-DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
		-DCMAKE_CXX_COMPILER="$CXX" \
		-DCMAKE_MAKE_PROGRAM="$NINJA" \
		-DCMAKE_CXX_FLAGS_DEBUG="$flags" \
		-DPython3_EXECUTABLE="$(command -v "$PYTHON")" \
		-DFG_BUILD_FUZZER=ON
	run_logged fuzz.build "$CMAKE" --build "$build" \
		--target freshgram_migration_fuzz \
		--parallel "${FG_JOBS:-2}" --verbose
	verify_fuzzer_commands "$build"
	run_logged fuzz.run "$build/freshgram_migration_fuzz" \
		-max_total_time="${FG_FUZZ_SECONDS:-120}" \
		-max_len=65536 \
		-artifact_prefix="$artifacts/" \
		-print_final_stats=1 \
		"$corpus"
	"$PYTHON" - "$out/fuzz-summary.txt" "$corpus" "$artifacts" <<'PY'
import sys
from pathlib import Path

summary, corpus, artifacts = map(Path, sys.argv[1:])
corpus_files = sum(path.is_file() for path in corpus.rglob("*"))
artifact_files = sum(path.is_file() for path in artifacts.rglob("*"))
summary.write_text(
    f"corpus_files={corpus_files}\n"
    f"artifact_files={artifact_files}\n"
)
print(summary.read_text(), end="")
PY
}

run_mull() {
	local runner=${MULL_RUNNER:-mull-runner}
	if ! command -v "$runner" >/dev/null 2>&1; then
		echo "Mull is unavailable: install a compiler-matched mull-runner/plugin; gate not run." >&2
		return 2
	fi
	local clang_major
	clang_major=$("$CXX" --version | sed -n '1s/.*clang version \([0-9][0-9]*\).*/\1/p')
	local plugin=${MULL_PLUGIN:-/usr/lib/mull-ir-frontend-$clang_major}
	if [[ -z "$clang_major" || ! -f "$plugin" ]]; then
		echo "Mull plugin for Clang $clang_major is unavailable at $plugin; gate not run." >&2
		return 2
	fi
	local version
	version=$("$runner" --version)
	if [[ -z "${MULL_PLUGIN:-}" ]] && ! grep -Fq "$plugin" <<< "$version"; then
		echo "Mull runner does not report the selected plugin $plugin; gate not run." >&2
		printf '%s\n' "$version" >&2
		return 2
	fi
	if [[ -n "${MULL_PLUGIN:-}" ]]; then
		printf 'Using explicit Mull plugin path: %s\n' "$plugin"
	fi
	local build="$out/mull-build"
	local flags="-g -O1 -fno-omit-frame-pointer -grecord-command-line -fpass-plugin=$plugin"
	mkdir -p "$build" "$out/mull-report"
	cat > "$out/mull.yml" <<'YAML'
includePaths:
  - ".*Telegram/SourceFiles/ayu/data/fresh_migration_v4\\.cpp$"
  - ".*Telegram/SourceFiles/ayu/data/fresh_legacy_copy\\.cpp$"
  - ".*Telegram/SourceFiles/ayu/data/message_rows\\.cpp$"
  - ".*Telegram/SourceFiles/ayu/data/fresh_database_schema\\.h$"
  - ".*Telegram/SourceFiles/ayu/data/fresh_sqlite_metadata\\.h$"
excludePaths:
  - ".*Telegram/SourceFiles/test/.*"
YAML
	run_logged mull.configure env MULL_CONFIG="$out/mull.yml" "$CMAKE" \
		-S "$test_root/crypto_migrations" \
		-B "$build" \
		-G Ninja \
		-DCMAKE_BUILD_TYPE=Debug \
		-DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
		-DCMAKE_CXX_COMPILER="$CXX" \
		-DCMAKE_MAKE_PROGRAM="$NINJA" \
		-DCMAKE_CXX_FLAGS_DEBUG="$flags" \
		-DPython3_EXECUTABLE="$(command -v "$PYTHON")"
	run_logged mull.build env MULL_CONFIG="$out/mull.yml" "$CMAKE" \
		--build "$build" --target crypto_migration_tests \
		--parallel "${FG_JOBS:-2}" --verbose
	"$NINJA" -C "$build" -t commands > "$build/ninja-commands.txt"
	"$PYTHON" - "$build/compile_commands.json" "$build/ninja-commands.txt" \
		"$plugin" <<'PY'
import json
import shlex
import sys
from pathlib import Path

compile_path, commands_path, plugin = sys.argv[1:]
compilation = json.loads(Path(compile_path).read_text())
if not compilation:
    raise SystemExit("Mull compile database is empty")
for entry in compilation:
    command = entry.get("command")
    if command is None:
        command = shlex.join(entry["arguments"])
    if "-grecord-command-line" not in command or f"-fpass-plugin={plugin}" not in command:
        raise SystemExit(f"Mull instrumentation missing from compile command: {command}")
print(f"Verified Mull plugin instrumentation for {len(compilation)} translation units.")
PY
	local min_score=${FG_MULL_MIN_SCORE:-50}
	run_logged mull.run env MULL_CONFIG="$out/mull.yml" "$runner" \
		--workers "${FG_JOBS:-2}" \
		--timeout "${FG_MULL_TIMEOUT_MS:-5000}" \
		--reporters IDE \
		--reporters SQLite \
		--report-dir "$out/mull-report" \
		--report-name migrations \
		--report-patch-base "$repo" \
		--mutation-score-threshold "$min_score" \
		"$build/crypto_migration_tests"
	printf 'Mutation score threshold: %s%%\nPlugin: %s\n' \
		"$min_score" "$plugin" | tee "$out/mull-summary.txt"
}

if [[ "$mode" == fuzz ]]; then
	run_fuzz
	echo "PASS: production-linked migration fuzz run; corpus and findings are in $out."
	exit 0
elif [[ "$mode" == mull ]]; then
	run_mull
	echo "PASS: Mull mutation gate completed at the configured score threshold."
	exit 0
fi

if [[ "$mode" == asan || "$mode" == pr ]]; then
	run_asan_canary
fi
if [[ "$mode" == tsan || "$mode" == tsan-smoke ]]; then
	run_tsan_canary
fi

profiles=("$mode")
if [[ "$mode" == pr ]]; then
	profiles=(plain asan)
fi
if [[ "$mode" == tsan || "$mode" == tsan-smoke ]]; then
	profiles=(tsan)
fi

for profile in "${profiles[@]}"; do
	for suite in ayu_migration crypto_migrations; do
		run_cpp_suite "$profile" "$suite"
	done
done
run_js_suite

if [[ "$mode" == tsan ]]; then
	echo 'PASS: TSan canary plus concurrent encrypted-VFS read/write/reopen workload; no full-client queue/IPC claim.'
elif [[ "$mode" == tsan-smoke ]]; then
	echo 'PASS: TSan instrumentation smoke only; no race-freedom claim.'
else
	echo "PASS: selected standalone test suites. No full-client validation implied."
fi
