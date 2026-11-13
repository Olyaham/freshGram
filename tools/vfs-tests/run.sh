#!/bin/sh
# Build and run the standalone FreshEncryptedVfs fault-injection tests.
#
# This does not build Telegram. It compiles only the VFS, the vendored SQLite
# amalgamation and the test harness.
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../.." && pwd)
src="$root/Telegram/SourceFiles"
vfs_base_ref=${VFS_BASE_REF:-9b41d8603661b483760d9dc6b9bd3cc92ffec870}
work=${TMPDIR:-/tmp}/opencode/freshgram-vfs-build
artifacts=${TMPDIR:-/tmp}/opencode/freshgram-vfs-artifacts
mkdir -p "$work" "$artifacts"

cc -O2 -c "$src/ayu/libs/sqlite/sqlite3.c" -o "$work/sqlite3.o"

flags=${VFS_TEST_FLAGS:--O2}
common_cxx="c++ -std=c++17 $flags -I$src -I$src/ayu/libs/sqlite \
	-DRAND_bytes=TestRAND_bytes -DHMAC=TestHMAC \
	-DEVP_EncryptUpdate=TestEVP_EncryptUpdate \
	-DEVP_DecryptUpdate=TestEVP_DecryptUpdate"

$common_cxx -o "$work/vfs_test_new" \
	"$here/vfs_test.cpp" "$src/ayu/data/fresh_encrypted_vfs.cpp" \
	"$work/sqlite3.o" -lcrypto -lpthread -ldl

git -C "$root" show "$vfs_base_ref:Telegram/SourceFiles/ayu/data/fresh_encrypted_vfs.cpp" \
	> "$work/fresh_encrypted_vfs_old.cpp"
$common_cxx -o "$work/vfs_test_old" \
	"$here/vfs_test.cpp" "$work/fresh_encrypted_vfs_old.cpp" \
	"$work/sqlite3.o" -lcrypto -lpthread -ldl

rm -rf "$artifacts"
mkdir -p "$artifacts"
"$work/vfs_test_new" --dir "$artifacts"
# The pre-fix VFS accepted an all-zero physical page as a valid zero page.
"$work/vfs_test_old" --dir "$artifacts" --zero-only --zero-expect ok
