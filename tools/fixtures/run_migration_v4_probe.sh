#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "$0")/../.." && pwd)"
source_root="$root/Telegram/SourceFiles"
fixture="$root/fixtures/synthetic-v3/plain/tdata/ayudata.db"
tmp="$(mktemp -d /tmp/opencode/freshgram-migration-v4.XXXXXX)"
trap 'rm -rf "$tmp"' EXIT

read -r -a qt_cflags <<< "$(pkg-config --cflags Qt6Core)"
read -r -a qt_libs <<< "$(pkg-config --libs Qt6Core sqlite3)"
"${CXX:-c++}" -std=c++20 -fPIC -O0 -g \
	-I"$source_root" "${qt_cflags[@]}" \
	"$root/tools/fixtures/migration_v4_probe.cpp" \
	"$source_root/ayu/data/fresh_migration_v4.cpp" \
	"$source_root/ayu/data/message_rows.cpp" \
	"${qt_libs[@]}" \
	-o "$tmp/migration_v4_probe"

cp "$fixture" "$tmp/synthetic-v3.sqlite"
"$tmp/migration_v4_probe" "$tmp/synthetic-v3.sqlite"
