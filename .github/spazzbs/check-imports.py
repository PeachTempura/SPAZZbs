"""Fails if any program or DLL in the package needs a DLL that is neither in
the package nor part of Windows. Usage: check-imports.py <stage> [system dir]"""
import os
import re
import sys

import pefile

stage = sys.argv[1]
system = sys.argv[2] if len(sys.argv) > 2 else None
binaries, names = [], set()
for root, _, files in os.walk(stage):
    for f in files:
        if f.lower().endswith((".exe", ".dll", ".pyd")):
            binaries.append(os.path.join(root, f))
            names.add(f.lower())
windows = {f.lower() for f in os.listdir(system)} if system else set()

# only used if the person installs Python for scripting
optional = {"python3.dll"}

missing = {}
for path in binaries:
    pe = pefile.PE(path, fast_load=True)
    pe.parse_data_directories([pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_IMPORT"]])
    for entry in getattr(pe, "DIRECTORY_ENTRY_IMPORT", []):
        dll = entry.dll.decode("ascii", "replace").lower()
        if dll in names or dll in windows or dll in optional or re.match(r"(api|ext)-ms-", dll):
            continue
        missing.setdefault(dll, []).append(os.path.relpath(path, stage))
    pe.close()

for dll, users in sorted(missing.items()):
    print(f"::error::{dll} is missing from the package (needed by {', '.join(users[:4])})")
print(f"Checked {len(binaries)} files, {len(missing)} missing DLLs")
sys.exit(1 if missing else 0)
