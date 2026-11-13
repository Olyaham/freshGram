#!/bin/sh
# Rebuild the pins and the scoped ayu commit-overlap evidence.
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/.." && pwd)
up=${UPSTREAM_REF:-HEAD}
down_ref=${DOWNSTREAM_REF:-origin/downstream/telegram-7.3.1}
scope=Telegram/SourceFiles/ayu

cd "$root"

{
	echo "upstream ref         $(git rev-parse "$up")"
	echo "upstream describe    $(git describe --tags --always "$up")"
	echo "downstream HEAD      $(git rev-parse "$down_ref")"
	echo "downstream describe  $(git describe --tags --always "$down_ref")"
	echo "merge-base           $(git merge-base "$up" "$down_ref")"
	echo
	echo "commits full:        upstream $(git rev-list --count "$(git merge-base "$up" "$down_ref")..$up") downstream $(git rev-list --count "$(git merge-base "$up" "$down_ref")..$down_ref")"
	echo "commits scoped ayu:  upstream $(git rev-list --count --no-merges "$up" --not "$down_ref" -- "$scope") downstream $(git rev-list --count --no-merges "$down_ref" --not "$up" -- "$scope")"
	echo "plugins_host:        upstream $(git rev-list --count "$up" --not "$down_ref" -- Telegram/plugins_host) downstream $(git rev-list --count "$down_ref" --not "$up" -- Telegram/plugins_host)"
} > "$here/refs.txt"

git rev-list --no-merges "$up" --not "$down_ref" -- "$scope" > "$here/upstream-ayu.commits"
git rev-list --no-merges "$down_ref" --not "$up" -- "$scope" > "$here/downstream-ayu.commits"

for side in upstream downstream; do
	: > "$here/$side-ayu.patchids"
	while read -r commit; do
		patch_id=$(git diff-tree --no-commit-id -p "$commit" \
			| git patch-id --stable | cut -d' ' -f1)
		if [ -n "$patch_id" ]; then
			printf '%s %s\n' "$patch_id" "$commit"
		fi
	done < "$here/$side-ayu.commits" >> "$here/$side-ayu.patchids"
done

git diff --name-status "$up" --not "$down_ref" -- "$scope" > "$here/upstream-ayu.files"
git diff --name-status "$down_ref" --not "$up" -- "$scope" > "$here/downstream-ayu.files"

python3 - "$here" <<'PY'
import sys
from pathlib import Path

here = Path(sys.argv[1])

def load(name):
    rows = []
    for line in (here / name).read_text().splitlines():
        if line.strip():
            rows.append(tuple(line.split()))
    return rows

up = load('upstream-ayu.patchids')
down = load('downstream-ayu.patchids')
ups = {p: c for p, c in up}
downs = {p: c for p, c in down}
common = sorted(set(ups) & set(downs))

lines = [
    f'upstream commits:   {len(up)}',
    f'downstream commits: {len(down)}',
    f'equivalent patches: {len(common)}',
    f'upstream-only:      {len(set(ups) - set(downs))}',
    f'downstream-only:    {len(set(downs) - set(ups))}',
    '',
    'equivalent (downstream upstream):',
]
lines += [f'  {downs[p]} {ups[p]}' for p in common]
lines += ['', 'downstream-only commits:']
lines += [f'  {c} {p}' for p, c in down if p not in ups]
(here / 'ayu-overlap.txt').write_text('\n'.join(lines) + '\n')
print(here / 'ayu-overlap.txt')
PY
