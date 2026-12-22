#!/usr/bin/env bash
# Runs firmware/main/crash.c in Espressif's emulator: a small program that crashes on purpose, a different way after
# each restart, and tells what the start after it knows. Then checks that tools/crash_lines.py names the right functions.
# Needs ESP-IDF's environment (export.sh) and Espressif's emulator (idf_tools.py install qemu-xtensa); QEMU=path names
# it when it isn't on the path.
#   tools/crash-rig/run.sh [BUILD_DIR]
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
build="${1:-/tmp/crash-rig}"
mkdir -p "$build"
idf.py -C "$here" -B "$build" -D SDKCONFIG="$build/sdkconfig" build > "$build/build.log" 2>&1 || { grep -E "error|undefined" "$build/build.log" | cut -c1-300 | head -20; exit 1; }
(cd "$build" && python -m esptool --chip esp32s3 merge_bin --fill-flash-size 4MB -o flash.bin @flash_args > /dev/null)
"${QEMU:-qemu-system-xtensa}" -nographic -machine esp32s3 -drive "file=$build/flash.bin,if=mtd,format=raw" > "$build/out.txt" 2>&1 < /dev/null &
qemu=$!
trap 'kill $qemu 2> /dev/null || true' EXIT
for _ in $(seq 60); do sleep 1; if grep -aq "RIG done" "$build/out.txt"; then break; fi; done
awk '/RIG round=/{p=1} p{print} /RIG end/{p=0}' "$build/out.txt" > "$build/told.txt"
"$here/../crash_lines.py" "$build/crash-rig.elf" < "$build/told.txt" | tee "$build/lines.txt"
missing=0
want() { grep -qE "$1" "$2" || { echo "MISSING: $1"; missing=1; }; }
want "restarted itself after .*the network task stopped responding" "$build/told.txt"
want "^0x[0-9a-f]+: wait_for_the_card" "$build/lines.txt"
want "^0x[0-9a-f]+: count_forever" "$build/lines.txt"
want "crashed after .*LoadProhibited .task \"vehicle\"" "$build/told.txt"
want "^0x[0-9a-f]+: read_a_pointer" "$build/lines.txt"
want "crashed after .*drive list out of order second line .task \"sync\"" "$build/told.txt"
want "^0x[0-9a-f]+: aborts" "$build/lines.txt"
want "nothing heard from house for too long" "$build/told.txt"
want "and 1 more before that" "$build/told.txt"
want "stack overflow in task link" "$build/told.txt"
want "InstrFetchProhibited .task \"nimble_host\"" "$build/told.txt"
want "^0x[0-9a-f]+: nowhere" "$build/lines.txt"
want "car line number 264 of round 4" "$build/told.txt"
grep -aq "RIG done" "$build/out.txt" || { echo "MISSING: the end"; missing=1; }
[ "$missing" = 0 ] && echo "All good: every crash said what it was and where."
exit "$missing"
