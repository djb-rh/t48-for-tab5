#!/bin/sh
# Builds the P4 Launcher release file into dist/:
#   t48-for-tab5-launcher-<ver>.zip   unzipped at the root of the launcher's SD card:
#                                     apps/t48/ (t48.papp, icon.png) and burner/ (the chip database)
# Usage: tools/release_launcher.sh v1.5
set -e
ver=${1:?usage: tools/release_launcher.sh <version>}
cd "$(dirname "$0")/.."
work=${TAB5_LAUNCHER_WORK:-$HOME/Developer/p4-launcher-test}
~/.platformio/penv/bin/python launcher/build.py
python3 tools/mkparts.py third_party/minipro sd/burner/db
mkdir -p dist
python3 - "$ver" "$work/build/t48" <<'PY'
import os, sys, zipfile
ver, app = sys.argv[1], sys.argv[2]
with zipfile.ZipFile(f"dist/t48-for-tab5-launcher-{ver}.zip", "w", zipfile.ZIP_DEFLATED) as z:
    for n in ("t48.papp", "icon.png"):
        z.write(os.path.join(app, n), f"apps/t48/{n}")
    for n in sorted(os.listdir("sd/burner/db")):
        z.write(f"sd/burner/db/{n}", f"burner/db/{n}")
    z.writestr("burner/images/README.txt",
               "ROM images go here. Reads from the T48 land here too.\n")
PY
ls -la "dist/t48-for-tab5-launcher-$ver.zip"
