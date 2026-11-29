#!/usr/bin/env bash
# Run only FreshGram standalone tests; never build or launch the full client.
set -Eeuo pipefail

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
repo=${FG_REPO:-$(git -C "$script_dir/.." rev-parse --show-toplevel)}
repo=$(cd -- "$repo" && pwd -P)
test_root="$repo/Telegram/SourceFiles/test"

mode=${1:-pr}
case "$mode" in
	pr|plain|asan|tsan-smoke|coverage) ;;
	*)
		echo "Usage: $0 [pr|plain|asan|tsan-smoke|coverage]" >&2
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
import re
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
    "crypto_migrations": ("crypto_migration_tests",),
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
    matches = [
        command for command in commands
        if target in command and re.search(r"(?:^|\s)-o(?:\s|=)", command)
    ]
    if not matches:
        raise SystemExit(f"no actual Ninja link command found for {target}")
    if not any(all(flag in command for flag in link_required) for command in matches):
        raise SystemExit(
            f"{profile} link command for {target} missing {link_required}: {matches}"
        )
    if profile == "plain" and any(
        any(flag in command for flag in forbidden) for command in matches
    ):
        raise SystemExit(f"plain link command for {target} is instrumented")

print(
    f"Verified {len(compilation)} compile commands and {len(targets)} "
    f"link commands: profile={profile}, suite={suite}"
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
print(f"JUnit: {len(cases)} tests, 0 failures: {path}")
Path(path).with_name("test-count.txt").write_text(f"{len(cases)}\n")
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
			local -a bins=("$build/crypto_migration_tests")
			local expected=1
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

if [[ "$mode" == asan || "$mode" == pr ]]; then
	run_asan_canary
fi
if [[ "$mode" == tsan-smoke ]]; then
	run_tsan_canary
fi

profiles=("$mode")
if [[ "$mode" == pr ]]; then
	profiles=(plain asan)
fi
if [[ "$mode" == tsan-smoke ]]; then
	profiles=(tsan)
fi

for profile in "${profiles[@]}"; do
	for suite in ayu_migration crypto_migrations; do
		run_cpp_suite "$profile" "$suite"
	done
done
run_js_suite

if [[ "$mode" == tsan-smoke ]]; then
	echo 'PASS: TSan instrumentation smoke only; no race-freedom claim.'
else
	echo "PASS: selected standalone test suites. No full-client validation implied."
fi
