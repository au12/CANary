#!/usr/bin/env bash
# Runs the engine on Espressif's emulated ESP32-S3, with the firmware's own memory settings and only as much internal
# memory as the radios leave in the car, and fails when anything it does takes that below 24 KB. (0.8.0 went down to
# nothing on every settings request, and restarted.)
# Needs ESP-IDF's environment (export.sh) and an emulator that has PSRAM for this chip: Espressif's esp-develop-9.2.2-20260417
# or newer. QEMU=path names it when it isn't on the path.
#   tools/memory-rig/run.sh [BUILD_DIR]
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
build="${1:-/tmp/memory-rig}"
floor=24576
mkdir -p "$build"
# the firmware's settings, without the parts that need a radio
sed -E '/^#/d;/^$/d;/CONFIG_BT|HTTPD|ESP_WIFI|LWIP|TRY_ALLOCATE_WIFI|IGNORE_NOTFOUND|SPIRAM_MODE|FLASHSIZE|SECONDARY_USB/d' "$here/../../firmware/sdkconfig.defaults" > "$build/defaults"
sed -i "s#partitions.csv#$here/../../firmware/partitions.csv#" "$build/defaults"
echo "CONFIG_ESPTOOLPY_FLASHSIZE_16MB=y" >> "$build/defaults"
echo "CONFIG_SPIRAM_MODE_QUAD=y" >> "$build/defaults" # what the emulator has; 4 MB of it are enough
rm -f "$build/sdkconfig"
idf.py -C "$here" -B "$build" -D SDKCONFIG="$build/sdkconfig" -D SDKCONFIG_DEFAULTS="$build/defaults" build > "$build/build.log" 2>&1 || { grep -E "error|undefined" "$build/build.log" | cut -c1-300 | head -20; exit 1; }
(cd "$build" && python -m esptool --chip esp32s3 merge_bin --fill-flash-size 16MB -o flash.bin @flash_args > /dev/null)
"${QEMU:-qemu-system-xtensa}" -nographic -machine esp32s3 -m 4M \
    -drive "file=$build/flash.bin,if=mtd,format=raw" > "$build/out.txt" 2>&1 < /dev/null &
qemu=$!
trap 'kill $qemu 2> /dev/null || true' EXIT
for _ in $(seq 400); do sleep 1; if grep -aqE "RIG done|Guru|assert failed|Rebooting" "$build/out.txt"; then break; fi; done
grep -aE "^RIG|assert|Guru|abort" "$build/out.txt" | tr -d '\r'
worst="$(grep -aoE "RIG worst=[0-9]+ answers=good" "$build/out.txt" | grep -oE "[0-9]+" || echo 0)"
if [ "$worst" -lt "$floor" ]; then echo "Not good: down to $worst bytes, at least $floor have to stay free."; exit 1; fi
echo "All good: never below $worst bytes."
