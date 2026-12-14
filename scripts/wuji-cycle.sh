#!/usr/bin/env bash
# One unattended wuji test cycle (UniXNU log-capture "automated cycle", with Android as the reader).
#   scripts/wuji-cycle.sh BOOT_IMG [LIMIT_SECONDS] [OUT_DIR]
# Android -> bootloader -> fastboot boot BOOT_IMG (RAM only, nothing is flashed) -> the image resets itself
# (wuji-autoreset, patch 0035) -> Android boots -> this boot's console is read from pstore (console-ramoops-0).
# LIMIT_SECONDS is how long to wait for Android to come back (default 600). Needs adb root (su) on Android.
set -uo pipefail
IMG=${1:?boot image}
LIMIT=${2:-600}
OUT=${3:-$HOME/code/unixnu/captures/$(date +%Y%m%d-%H%M%S)}
export PATH=/opt/homebrew/bin:$PATH
mkdir -p "$OUT"
log() { printf '%s %s\n' "$(date +%T)" "$*" | tee -a "$OUT/cycle.log"; }

adb_serial() { adb devices | awk 'NR>1 && $2=="device" {print $1; exit}'; }
fb_serial() { fastboot devices | awk '{print $1; exit}'; }

shasum -a 256 "$IMG" | tee "$OUT/image.sha256" >/dev/null
log "image $IMG"
serial=$(adb_serial)
if [ -n "$serial" ]; then
  log "android $serial: reboot bootloader"
  adb -s "$serial" reboot bootloader
elif [ -z "$(fb_serial)" ]; then
  log "no device in Android or fastboot"; exit 2
fi
for _ in $(seq 1 90); do [ -n "$(fb_serial)" ] && break; sleep 1; done
product=$(fastboot getvar product 2>&1 | awk -F': ' '/^product:/ {print $2}')
if [ "$product" != "Wuji" ]; then log "fastboot product '$product' is not Wuji"; exit 3; fi
start=$(date +%s)
log "fastboot boot"
fastboot boot "$IMG" >>"$OUT/cycle.log" 2>&1 || { log "fastboot boot failed"; exit 4; }

back=""
while [ $(( $(date +%s) - start )) -lt "$LIMIT" ]; do
  serial=$(adb_serial)
  if [ -n "$serial" ]; then back=$(( $(date +%s) - start )); break; fi
  sleep 3
done
if [ -z "$back" ]; then
  log "Android did not return within ${LIMIT}s (hang, or the reset did not land in Android)"
  printf '{"image":"%s","returned":false,"limit":%s}\n' "$IMG" "$LIMIT" > "$OUT/cycle.json"
  exit 5
fi
log "Android back after ${back}s ($serial); waiting for boot completion"
adb -s "$serial" wait-for-device
for _ in $(seq 1 120); do
  [ "$(adb -s "$serial" shell getprop sys.boot_completed 2>/dev/null | tr -d '\r')" = "1" ] && break; sleep 2
done
adb -s "$serial" shell 'su -c "ls -la /sys/fs/pstore"' > "$OUT/pstore.txt" 2>&1
adb -s "$serial" shell 'su -c "cat /sys/fs/pstore/console-ramoops-0"' > "$OUT/console.txt" 2>/dev/null
adb -s "$serial" shell 'getprop ro.boot.bootreason; getprop sys.boot.reason' > "$OUT/bootreason.txt" 2>&1
bytes=$(wc -c < "$OUT/console.txt" | tr -d ' ')
fresh=false
grep -q 'wuji-ramoops: console mirrored' "$OUT/console.txt" && fresh=true
ended=$(grep -m1 -o 'wuji-autoreset: [^;]*' "$OUT/console.txt" | grep -v armed | tail -1)
log "console-ramoops-0: ${bytes} bytes, xnu log: ${fresh}, reset: ${ended:-none}"
printf '{"image":"%s","returned":true,"seconds":%s,"log_bytes":%s,"xnu_log":%s}\n' "$IMG" "$back" "$bytes" "$fresh" > "$OUT/cycle.json"
echo "$OUT"
