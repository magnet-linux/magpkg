#!/usr/bin/env python3
"""Collect module license notices for the statically linked release."""
import json
from pathlib import Path
import shutil
import subprocess
import sys

destination = Path(sys.argv[1])
data = subprocess.check_output(["go", "list", "-m", "-json", "all"], text=True)
decoder = json.JSONDecoder()
while data.strip():
    module, end = decoder.raw_decode(data.lstrip())
    data = data.lstrip()[end:]
    if module.get("Main"):
        continue
    directory = Path(module["Dir"])
    target = destination / (module["Path"] + "@" + module["Version"])
    notices = [p for p in directory.iterdir() if p.is_file() and
               p.name.upper().startswith(("LICENSE", "UNLICENSE", "COPYING", "NOTICE", "AUTHORS", "PATENTS"))]
    if not notices:
        raise SystemExit(f"No license notice found for {module['Path']}")
    target.mkdir(parents=True, exist_ok=True)
    for notice in notices:
        shutil.copyfile(notice, target / notice.name)
