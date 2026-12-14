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
if [ -n "$serial" ]; then
  adb -s "$serial" exec-out "$READ" > "$OUT/before.bin" 2>/dev/null
  before=$(python3 "$HERE/wuji-log-read.py" "$OUT/before.bin" /dev/null | python3 -c 'import json,sys; print(json.load(sys.stdin).get("boot_id",0))')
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
adb -s "$serial" exec-out "su -c '/data/local/tmp/pinfile rawread /data/unixnu/wuji-log.img /dev/block/by-name/userdata 2>/dev/null'" > "$OUT/log.bin" 2>/dev/null
adb -s "$serial" shell 'getprop ro.boot.bootreason; getprop sys.boot.reason' > "$OUT/bootreason.txt" 2>&1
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
