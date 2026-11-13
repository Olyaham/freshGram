#!/bin/sh
# Independent AYV1/AYV2 read-side check using OpenSSL AES_ige_encrypt and zlib.
#
# build+run: tools/fixtures/run_crosscheck.sh [fixtures-dir]
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../.." && pwd)
fixtures=${1:-"$root/fixtures"}
seed='freshGram synthetic fixture localKey v1; not a real key'
work=${TMPDIR:-/tmp}/opencode/freshgram-ayv-crosscheck
mkdir -p "$work"

cc -O2 -Wno-deprecated-declarations -o "$work/ayv_crosscheck" \
	"$here/ayv_crosscheck.c" -lcrypto -lz

openssl_vector=$("$work/ayv_crosscheck" ige-vector)
python_vector=$(python3 - "$here" <<'PY'
import sys
sys.path.insert(0, sys.argv[1])
import freshgram_fixtures as f
key = bytes(range(32))
iv = bytes(range(0x20, 0x40))
plain = bytes(range(0x40, 0x70))
print(f.ige_encrypt(plain, key, iv).hex())
PY
)
if [ "$openssl_vector" != "$python_vector" ]; then
	echo "AES-IGE vector mismatch: openssl=$openssl_vector python=$python_vector" >&2
	exit 1
fi
echo "AES-IGE vector matches OpenSSL"

"$work/ayv_crosscheck" open "$seed" \
	"$fixtures/synthetic-v3/ayv1/tdata/ayudata.enc" ayv1 "$work/ayv1.db" >/dev/null
"$work/ayv_crosscheck" open "$seed" \
	"$fixtures/synthetic-v3/ayv2/tdata/fresh_backups/freshdata_backup_1700000000.enc" \
	ayv2 "$work/ayv2.db" >/dev/null

"$work/ayv_crosscheck" fgv-open "$seed" \
	"$fixtures/synthetic-v3/fgv2/tdata/ayudata.enc" ayu-snapshot-v1 "$work/fgv2.db" >/dev/null
"$work/ayv_crosscheck" fgv-open "$seed" \
	"$fixtures/synthetic-v3/fgv2/tdata/ayu_backups/ayudata_backup_1700000000.enc" \
	"ayu-backup-v1:ayudata_backup_1700000000.enc" "$work/fgv2-backup.db" >/dev/null
"$work/ayv_crosscheck" fgv-open "$seed" \
	"$fixtures/synthetic-v3/fgv1/tdata/ayudata.enc" ayu-snapshot-v1 "$work/fgv1.db" >/dev/null

for recovered in ayv1 ayv2 fgv1 fgv2 fgv2-backup; do
	cmp "$fixtures/synthetic-v3/plain/tdata/ayudata.db" "$work/$recovered.db"
done

python3 - "$fixtures/synthetic-v3/plain/tdata/ayudata.db" "$work" <<'PY'
import base64
import sqlite3
import sys

db, work = sys.argv[1], sys.argv[2]
conn = sqlite3.connect(db)
text = conn.execute(
    'SELECT text FROM DeletedMessage WHERE fakeId = 2').fetchone()[0]
assert text.startswith('ayu2:'), text[:5]
open(work + '/row-text.fgv', 'wb').write(base64.b64decode(text[5:]))
blob = conn.execute(
    'SELECT textEntities FROM DeletedMessage WHERE fakeId = 3').fetchone()[0]
assert blob.startswith(b'FGV1'), blob[:4]
open(work + '/row-blob.fgv', 'wb').write(blob)
PY

"$work/ayv_crosscheck" fgv-open "$seed" "$work/row-text.fgv" \
	'ayu-row-v1:DeletedMessage:1001:-1001234567890:102:text' \
	"$work/row-text.plain" >/dev/null
"$work/ayv_crosscheck" fgv-open "$seed" "$work/row-blob.fgv" '' \
	"$work/row-blob.plain" >/dev/null
printf 'sealed ayu2 text' > "$work/row-text.want"
printf 'legacy fgv1 entities' > "$work/row-blob.want"
cmp "$work/row-text.want" "$work/row-text.plain"
cmp "$work/row-blob.want" "$work/row-blob.plain"
echo "AYV1/AYV2/FGV1/FGV2 fixtures authenticate and decrypt byte-identically to the plain snapshot"
echo "row-level ayu2/FGV1 envelopes open under their exact AAD contexts"
