# FreshGram audit bundle

This branch contains the audit reports (`results/00`–`07`), reproducibility
scripts, commit-overlap inventory and synthetic-only fixtures/evidence. No real
`tdata`, production keys, profiles, screenshots or build outputs are included.

The reports were produced in an isolated workspace with sibling checkouts named
`upstream/` and `downstream/`. In those reports, `upstream/Telegram/...` maps to
`Telegram/...` at this repository root. `downstream/Telegram/...` refers to the
pinned Olyaham ref recorded in `evidence/refs.txt`; the downstream source tree is
not copied into this branch.

The `tools/fixtures` scripts work from this repository root. The overlap
collector defaults to `origin/downstream/telegram-7.3.1`; override it with
`DOWNSTREAM_REF` if the pinned branch has another local ref name. The VFS
negative-control test uses the pinned upstream commit by default; override it
with `VFS_BASE_REF` only when intentionally testing another baseline.

The audit conclusion is **NO-GO** for retiring downstream profile support.
Reports explicitly preserve open findings and do not claim a successful legacy
profile migration or a Debug build of the current source.
