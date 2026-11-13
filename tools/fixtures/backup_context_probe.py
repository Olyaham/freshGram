#!/usr/bin/env python3
import importlib.util
import json
from pathlib import Path

root = Path(__file__).resolve().parents[2]
fixture_module = root / "tools/fixtures/freshgram_fixtures.py"
spec = importlib.util.spec_from_file_location("freshgram_fixtures", fixture_module)
fixtures = importlib.util.module_from_spec(spec)
spec.loader.exec_module(fixtures)
manifest = json.loads((root / "fixtures/manifest.json").read_text())
entry = next(
    item for item in manifest["files"]
    if item["profile"] == "fgv2" and "ayu_backups" in item["path"]
)
path = root / "fixtures" / entry["path"]
sealed = path.read_bytes()
old_name = path.name
new_name = old_name.replace("ayudata_", "freshdata_", 1)
fixtures.fgv_open(sealed, "ayu-backup-v1:" + old_name)
try:
    fixtures.fgv_open(sealed, "ayu-backup-v1:" + new_name)
except Exception as error:
    print(f"REPRODUCED: {old_name} authenticates; {new_name} fails ({type(error).__name__})")
else:
    raise SystemExit("renamed backup context unexpectedly authenticated")
