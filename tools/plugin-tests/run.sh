#!/bin/sh
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../.." && pwd)
src="$root/Telegram/plugins_host/src"
tests="$root/Telegram/plugins_host/tests"
sqlite="$root/Telegram/SourceFiles/ayu/libs/sqlite"
work=${TMPDIR:-/tmp}/opencode/freshgram-plugin-permissions
mkdir -p "$work"

c++ -std=c++20 -O2 -I"$src" \
	-o "$work/permissions_test" \
	"$here/permissions_test.cpp" \
	"$src/fgpl/permissions.cpp" \
	"$src/fgpl/semver.cpp"

"$work/permissions_test"

c++ -std=c++20 -O2 -I"$src" \
	-o "$work/queue_test" \
	"$here/queue_test.cpp" \
	"$src/fgpl/cbor.cpp"

"$work/queue_test"

c++ -std=c++20 -O2 -I"$src" \
	-o "$work/ipc_test" \
	"$here/ipc_test.cpp" \
	"$src/fgpl/ipc.cpp" \
	"$src/fgpl/ipc_posix.cpp" \
	"$src/fgpl/cbor.cpp"

"$work/ipc_test"

cc -std=c11 -O2 -DSQLITE_ENABLE_FTS5 -DSQLITE_ENABLE_DBSTAT_VTAB \
	-I"$sqlite" \
	-c "$sqlite/sqlite3.c" \
	-o "$work/sqlite3.o"

c++ -std=c++20 -O2 -pthread -I"$src" -I"$tests" -I"$sqlite" \
	-o "$work/database_test" \
	"$tests/test_database.cpp" \
	"$src/fgpl/database.cpp" \
	"$src/fgpl/cbor.cpp" \
	"$work/sqlite3.o" \
	-ldl

"$work/database_test"
