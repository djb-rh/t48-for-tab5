#!/usr/bin/env bash
# The ESP flashing library (src/espflash) checked on this computer, with nothing but a C++ compiler and python3:
#   1. its unit tests (tools/esp/test),
#   2. hostflash (the same library behind a socket or a serial port, tools/esp/hostflash) writing packages into
#      tools/esp/sim/esp_rom_sim.py, a software ESP ROM bootloader.
# The simulator is checked against the real esptool first when one is installed, so a pass means this library and
# esptool agree on the wire protocol.
#
# Usage: tools/esp/run_tests.sh
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
LIB="$ROOT/src/espflash"
SIM="$ROOT/tools/esp/sim/esp_rom_sim.py"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
HOSTFLASH="$WORK/hostflash"
PORT=${SIM_PORT:-5655}
PASS=0
FAIL=0
CXX=${CXX:-c++}
FLAGS="-std=gnu++17 -O1 -Wall -Wextra -Wno-unused-parameter -I$LIB"

echo "== unit tests"
$CXX $FLAGS -I"$ROOT/tools/esp/test" "$ROOT/tools/esp/test/test_main.cpp" "$LIB"/*.cpp -o "$WORK/unit"
"$WORK/unit" | tail -1
$CXX $FLAGS "$ROOT/tools/esp/hostflash/main.cpp" "$LIB"/*.cpp -o "$HOSTFLASH"

ok() { echo "  PASS  $1"; PASS=$((PASS + 1)); }
bad() { echo "  FAIL  $1"; FAIL=$((FAIL + 1)); }

start_sim() {  # chip dumpfile [extra args]
    local chip=$1 dump=$2
    shift 2
    python3 "$SIM" --chip "$chip" --port "$PORT" --dump "$dump" --log "$dump.log" "$@" >/dev/null &
    SIM_PID=$!
    for _ in $(seq 50); do
        if python3 -c "import socket,sys; s=socket.socket(); s.settimeout(0.1); sys.exit(s.connect_ex(('127.0.0.1',$PORT)))" 2>/dev/null; then
            # that probe consumed one session; restart with the real one
            wait "$SIM_PID" 2>/dev/null || true
            python3 "$SIM" --chip "$chip" --port "$PORT" --dump "$dump" --log "$dump.log" "$@" >/dev/null &
            SIM_PID=$!
            sleep 0.3
            return
        fi
        sleep 0.1
    done
    echo "simulator did not start" >&2
    exit 1
}

# region_equals dump offset file
region_equals() {
    python3 - "$1" "$2" "$3" <<'EOF'
import sys
dump, off, f = sys.argv[1], int(sys.argv[2], 0), sys.argv[3]
d = open(dump, 'rb').read(); a = open(f, 'rb').read()
sys.exit(0 if d[off:off + len(a)] == a else 1)
EOF
}

# Fake "images": an app with a correct ESP image header for the chip, plus raw data.
make_image() {  # out chip_id size
    python3 - "$1" "$2" "$3" <<'EOF'
import os, struct, sys
out, chip_id, size = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
hdr = bytes([0xE9, 1, 2, 0x20]) + struct.pack('<I', 0x40080000) + bytes([0xEE, 0, 0, 0]) + struct.pack('<H', chip_id) + bytes(10)
open(out, 'wb').write(hdr + os.urandom(size - len(hdr)))
EOF
}

head -c 3072 /dev/urandom >"$WORK/part.bin"
head -c 4096 /dev/urandom >"$WORK/exact4k.bin"

chip_id() {  # the image header's chip id
    case $1 in esp32) echo 0 ;; esp32s2) echo 2 ;; esp32s3) echo 9 ;; esp32c3) echo 5 ;; esp32c6) echo 13 ;; esac
}

echo "== simulator vs real esptool"
if command -v esptool >/dev/null 2>&1; then
    make_image "$WORK/app.bin" 9 70001
    start_sim esp32s3 "$WORK/esptool.dump"
    if esptool --chip auto --port "socket://127.0.0.1:$PORT" --before no-reset --after no-reset --no-stub \
        write-flash 0x10000 "$WORK/app.bin" >"$WORK/esptool.out" 2>&1 && wait "$SIM_PID" &&
        region_equals "$WORK/esptool.dump" 0x10000 "$WORK/app.bin"; then
        ok "esptool writes + verifies through the simulator"
    else
        bad "esptool vs simulator (see output below)"
        cat "$WORK/esptool.out"
    fi
else
    echo "  SKIP  esptool not installed"
fi

echo "== hostflash per chip"
for chip in esp32 esp32s2 esp32s3 esp32c3 esp32c6; do
    make_image "$WORK/app_$chip.bin" "$(chip_id $chip)" 150001
    cat >"$WORK/manifest_$chip.json" <<EOF
{ "name": "sim test", "builds": [
  { "chipFamily": "ESP8266", "parts": [ { "path": "nope.bin", "offset": 0 } ] },
  { "chipFamily": "$(echo $chip | sed 's/esp32/ESP32/; s/ESP32s/ESP32-S/; s/ESP32c/ESP32-C/')",
    "parts": [ { "path": "app_$chip.bin", "offset": "0x10000" },
               { "path": "part.bin", "offset": 32768 },
               { "path": "exact4k.bin", "offset": "0x9000" } ] } ] }
EOF
    start_sim "$chip" "$WORK/$chip.dump"
    if "$HOSTFLASH" --port "socket://127.0.0.1:$PORT" --manifest "$WORK/manifest_$chip.json" >"$WORK/$chip.out" 2>&1 &&
        wait "$SIM_PID" &&
        region_equals "$WORK/$chip.dump" 0x10000 "$WORK/app_$chip.bin" &&
        region_equals "$WORK/$chip.dump" 0x8000 "$WORK/part.bin" &&
        region_equals "$WORK/$chip.dump" 0x9000 "$WORK/exact4k.bin"; then
        ok "$chip: manifest with 3 parts written and verified"
    else
        bad "$chip"
        cat "$WORK/$chip.out"
        tail -5 "$WORK/$chip.dump.log" 2>/dev/null || true
    fi
done

echo "== safety checks"
# Wrong-chip image must be refused before anything is erased.
make_image "$WORK/s3app.bin" 9 8192
start_sim esp32c3 "$WORK/wrong.dump"
if "$HOSTFLASH" --port "socket://127.0.0.1:$PORT" --bin "$WORK/s3app.bin@0x10000" >"$WORK/wrong.out" 2>&1; then
    bad "ESP32-S3 image accepted for an ESP32-C3"
else
    if grep -q "built for chip id 9" "$WORK/wrong.out"; then ok "S3 image refused on C3"; else bad "wrong error: $(tail -1 "$WORK/wrong.out")"; fi
fi
wait "$SIM_PID" || true

# Build missing for the detected chip.
start_sim esp32 "$WORK/nobuild.dump"
echo '{"name":"x","builds":[{"chipFamily":"ESP32-S3","parts":[{"path":"part.bin","offset":0}]}]}' >"$WORK/s3only.json"
if "$HOSTFLASH" --port "socket://127.0.0.1:$PORT" --manifest "$WORK/s3only.json" >"$WORK/nobuild.out" 2>&1; then
    bad "flashed although manifest has no ESP32 build"
else
    if grep -q "no build for ESP32" "$WORK/nobuild.out"; then ok "missing chip build reported"; else bad "wrong error: $(tail -1 "$WORK/nobuild.out")"; fi
fi
wait "$SIM_PID" || true

# Unaligned offset rejected.
start_sim esp32s3 "$WORK/unal.dump"
if "$HOSTFLASH" --port "socket://127.0.0.1:$PORT" --bin "$WORK/part.bin@0x10010" >"$WORK/unal.out" 2>&1; then
    bad "unaligned offset accepted"
else
    if grep -q "not 4 KB aligned" "$WORK/unal.out"; then ok "unaligned offset refused"; else bad "wrong error: $(tail -1 "$WORK/unal.out")"; fi
fi
wait "$SIM_PID" || true

echo "== verify only, and probe"
make_image "$WORK/v.bin" 9 40001
cp "$WORK/v.bin" "$WORK/v_other.bin"
printf 'X' | dd of="$WORK/v_other.bin" bs=1 seek=30000 conv=notrunc 2>/dev/null
start_sim esp32s3 "$WORK/v.dump"
"$HOSTFLASH" --port "socket://127.0.0.1:$PORT" --bin "$WORK/v.bin@0x10000" >"$WORK/v1.out" 2>&1 || true
wait "$SIM_PID" || true
start_sim esp32s3 "$WORK/v2.dump" --load "$WORK/v.dump"
if "$HOSTFLASH" --port "socket://127.0.0.1:$PORT" --verify-only --bin "$WORK/v.bin@0x10000" >"$WORK/v2.out" 2>&1 &&
    grep -q "OK: ESP32-S3, 0 bytes" "$WORK/v2.out"; then
    ok "verify only passes on what was written"
else
    bad "verify only: $(tail -1 "$WORK/v2.out" 2>/dev/null)"
fi
wait "$SIM_PID" || true
start_sim esp32s3 "$WORK/v3.dump" --load "$WORK/v.dump"
if "$HOSTFLASH" --port "socket://127.0.0.1:$PORT" --verify-only --bin "$WORK/v_other.bin@0x10000" >"$WORK/v3.out" 2>&1; then
    bad "verify only passed a file that differs by one byte"
else
    if grep -q "does not hold" "$WORK/v3.out"; then ok "verify only catches one changed byte"; else bad "wrong error: $(tail -1 "$WORK/v3.out")"; fi
fi
wait "$SIM_PID" || true
if cmp -s "$WORK/v.dump" "$WORK/v2.dump" && cmp -s "$WORK/v.dump" "$WORK/v3.dump"; then
    ok "verify only writes nothing"
else
    bad "verify only changed the flash"
fi

start_sim esp32c3 "$WORK/p.dump"
if "$HOSTFLASH" --port "socket://127.0.0.1:$PORT" --probe >"$WORK/p.out" 2>&1 && grep -q "OK: ESP32-C3" "$WORK/p.out"; then
    ok "probe names the chip"
else
    bad "probe: $(tail -1 "$WORK/p.out")"
fi
wait "$SIM_PID" || true

echo
echo "passed $PASS, failed $FAIL"
[[ $FAIL -eq 0 ]]
