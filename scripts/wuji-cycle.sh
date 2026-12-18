#!/usr/bin/env bash
# One unattended wuji test cycle (UniXNU log-capture "automated cycle", with Android as the reader).
#   scripts/wuji-cycle.sh BOOT_IMG [LIMIT_SECONDS] [OUT_DIR]
# Android -> bootloader -> fastboot boot BOOT_IMG (RAM only, nothing is flashed) -> the image resets itself
# (wuji-autoreset, patch 0035) -> Android boots -> this boot's console is read raw from the pinned log file
# /data/unixnu/wuji-log.img (pinfile rawread, below the encryption layer) and decoded by scripts/wuji-log-read.py.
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

HERE=$(cd "$(dirname "$0")" && pwd)
READ="su -c '/data/local/tmp/pinfile rawread /data/unixnu/wuji-log.img /dev/block/by-name/userdata 4096 2>/dev/null'"
shasum -a 256 "$IMG" | tee "$OUT/image.sha256" >/dev/null
log "image $IMG"
serial=$(adb_serial)
python3 "$HERE/wuji-memory-check.py" --boot --serial "$serial" "$IMG" || exit 7
if [ -n "$serial" ]; then
  adb -s "$serial" exec-out "$READ" > "$OUT/before.bin" 2>/dev/null
  before=$(python3 "$HERE/wuji-log-read.py" "$OUT/before.bin" /dev/null | python3 -c 'import json,sys; print(json.load(sys.stdin).get("boot_id",0))')
  # Clear block 0 of both log files (BootLog's window and the kernel's console mirror), raw and only if it still holds what was
  # read: a run that stops before its first write then shows no log, not the previous run's (as apfs-13-ipifix-1 did). Each
  # previous log was already pulled by the cycle that ran it.
  head -c 4096 /dev/zero > "$OUT/zero4k"
  adb -s "$serial" push "$OUT/zero4k" /data/local/tmp/zero4k >/dev/null 2>&1
  for f in wuji-log wuji-con; do
    OLDSUM=$(adb -s "$serial" exec-out "su -c '/data/local/tmp/pinfile rawreadat /data/unixnu/$f.img /dev/block/by-name/userdata 0 4096 2>/dev/null'" | shasum -a 256 | cut -c1-64)
    adb -s "$serial" shell "su -c '/data/local/tmp/pinfile rawwriteat /data/unixnu/$f.img /dev/block/by-name/userdata 0 $OLDSUM --yes < /data/local/tmp/zero4k'" >> "$OUT/cycle.log" 2>&1
    NOW=$(adb -s "$serial" exec-out "su -c '/data/local/tmp/pinfile rawreadat /data/unixnu/$f.img /dev/block/by-name/userdata 0 4096 2>/dev/null'" | shasum -a 256 | cut -c1-64)
    if [ "$NOW" != "$(shasum -a 256 < "$OUT/zero4k" | cut -c1-64)" ]; then log "$f.img: header not cleared"; exit 6; fi
  done
  log "android $serial: log headers cleared; reboot bootloader"
  adb -s "$serial" reboot bootloader
elif [ -z "$(fb_serial)" ]; then
  log "no device in Android or fastboot"; exit 2
fi
for _ in $(seq 1 90); do [ -n "$(fb_serial)" ] && break; sleep 1; done
# Keep the RAM check and the boot bound to the same device.
target=${serial:-$(fb_serial)}
[ -n "$target" ] || exit 3
# getvar can hang on a fresh USB enumeration (2026-12-19: 8 min until the bootloader gave up and booted Android): retry with a bound.
product=""
for _ in 1 2 3; do
  product=$(timeout 15 fastboot -s "$target" getvar product 2>&1 | awk -F': ' '/^product:/ {print $2}')
  [ -n "$product" ] && break; sleep 2
done
if [ "$product" != "Wuji" ]; then log "fastboot product '$product' is not Wuji"; exit 3; fi
start=$(date +%s)
log "fastboot boot"
fastboot -s "$target" boot "$IMG" >>"$OUT/cycle.log" 2>&1 || { log "fastboot boot failed"; exit 4; }

back=""
while [ $(( $(date +%s) - start )) -lt "$LIMIT" ]; do
  serial=$(adb_serial)
  if [ "$serial" = "$target" ]; then back=$(( $(date +%s) - start )); break; fi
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
adb -s "$serial" exec-out "su -c '/data/local/tmp/pinfile rawread /data/unixnu/wuji-log.img /dev/block/by-name/userdata 2>/dev/null'" > "$OUT/log.bin" 2>/dev/null
adb -s "$serial" shell 'getprop ro.boot.bootreason; getprop sys.boot.reason' > "$OUT/bootreason.txt" 2>&1
# Android's own early logs (the touch HAL prints its setup once, right after boot; logcat rotates within minutes).
adb -s "$serial" shell 'logcat -d -b all' > "$OUT/android-logcat.txt" 2>/dev/null
adb -s "$serial" shell 'dmesg' > "$OUT/android-dmesg.txt" 2>/dev/null
# The kernel's own console mirror (patch 0037), written directly through the UFS transport: present even when BootLog stalls.
adb -s "$serial" exec-out "su -c '/data/local/tmp/pinfile rawread /data/unixnu/wuji-con.img /dev/block/by-name/userdata 2>/dev/null'" > "$OUT/con.bin" 2>/dev/null
python3 "$HERE/wuji-log-read.py" "$OUT/con.bin" "$OUT/console-wuji.txt" > "$OUT/con-header.json" 2>/dev/null
log "console mirror $(cat "$OUT/con-header.json" 2>/dev/null)"
magic=$(head -c 8 "$OUT/log.bin" 2>/dev/null)
if [ "$magic" = "SHLOG001" ]; then
  # UniXNU's BootLog (log=1) writes this file through ShengUfs: decode with UniXNU-sheng's reader.
  python3 "$HERE/read-sheng-log.py" --decode "$OUT/log.bin" --out "$OUT/decoded" > "$OUT/decode.txt" 2>&1
  run=$(ls -d "$OUT"/decoded/*/ 2>/dev/null | head -1)
  boot_id=$(grep -m1 '^boot_id=' "$run/header.txt" 2>/dev/null | cut -d= -f2)
  before_id=$(python3 -c "import struct,sys; b=open(sys.argv[1],'rb').read(); print(struct.unpack_from('<Q',b,16)[0] if b[:8]==b'SHLOG001' else 0)" "$OUT/before.bin" 2>/dev/null)
  cat "$run"/*.txt > "$OUT/console.txt" 2>/dev/null
  header="{\"format\":\"SHLOG001\",\"boot_id\":${boot_id:-0},\"decoded\":\"${run}\"}"
  fresh=false; [ -n "$boot_id" ] && [ "$boot_id" != "${before_id:-0}" ] && fresh=true
  # diag=1: BootDiagExport.c's export (screenshots, crash reports, the unified log) in the export region, the pinned file
  # wuji-export.img (patch 0046). Only a fresh header's export belongs to this run.
  range=$(python3 "$HERE/wuji-diag-read.py" range "$OUT/log.bin" 2>>"$OUT/cycle.log")
  if [ "$fresh" = true ] && [ -n "$range" ]; then
    set -- $range
    adb -s "$serial" exec-out "su -c '/data/local/tmp/pinfile rawreadat /data/unixnu/wuji-export.img /dev/block/by-name/userdata $1 $2 2>/dev/null'" > "$OUT/diag.bin" 2>/dev/null
    python3 "$HERE/wuji-diag-read.py" unpack "$OUT/diag.bin" "$OUT/log.bin" "$OUT/export" >> "$OUT/cycle.log" 2>&1
    log "diag export: $2 bytes at $1 -> $OUT/export/diag ($(ls "$OUT"/export/diag/files 2>/dev/null | wc -l | tr -d ' ') top-level entries)"
  else
    log "diag export: none"
  fi
else
  header=$(python3 "$HERE/wuji-log-read.py" "$OUT/log.bin" "$OUT/console.txt")
  boot_id=$(echo "$header" | python3 -c 'import json,sys; print(json.load(sys.stdin).get("boot_id",0))')
  fresh=false
  [ "$boot_id" != "0" ] && [ "$boot_id" != "${before:-0}" ] && fresh=true
fi
echo "$header" > "$OUT/header.json"
bytes=$(wc -c < "$OUT/console.txt" 2>/dev/null | tr -d ' ')
ended=$(grep -a -o 'wuji-autoreset: [^;]*' "$OUT/console.txt" 2>/dev/null | grep -v armed | tail -1)
log "log header $header"
log "console ${bytes:-0} bytes, fresh: ${fresh}, reset: ${ended:-none}"
printf '{"image":"%s","returned":true,"seconds":%s,"log_bytes":%s,"fresh":%s,"header":%s}\n' "$IMG" "$back" "${bytes:-0}" "$fresh" "$header" > "$OUT/cycle.json"
echo "$OUT"
