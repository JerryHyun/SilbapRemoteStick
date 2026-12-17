"""Fails when firmware code restarts the chip anywhere but main/safe_restart.c.

GPIO0 (the only button) is a strapping pin: a restart while it is held can leave the chip in ROM download mode
(dark LCD, no disk). safe_restart() waits for the release (restart_gate); a bare esp_restart() elsewhere would
bypass that rule. Comments are ignored.

Usage: test_restart_guard.py <repo root>
"""
import pathlib
import re
import sys

root = pathlib.Path(sys.argv[1])
CALL = re.compile(r"\b(esp_restart|esp_restart_noos|esp_rom_software_reset_system|software_reset)\s*\(")
ALLOWED = {pathlib.Path("main/safe_restart.c")}
bad = []
for d in ("main", "components"):
    for p in sorted((root / d).rglob("*.c")):
        rel = p.relative_to(root)
        if rel in ALLOWED:
            continue
        text = p.read_text(encoding="utf-8", errors="replace")
        text = re.sub(r"/\*.*?\*/", lambda m: "\n" * m.group(0).count("\n"), text, flags=re.S)
        text = re.sub(r"//[^\n]*", "", text)
        for n, line in enumerate(text.splitlines(), 1):
            if CALL.search(line):
                bad.append(f"{rel}:{n}: {line.strip()}")
if bad:
    print("restart outside safe_restart.c (use safe_restart()):")
    print("\n".join(bad))
    sys.exit(1)
print("restart guard ok")
