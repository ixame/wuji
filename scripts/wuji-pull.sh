#!/usr/bin/env bash
# Read the last iPadOS boot's console and log back from Android, without booting anything (the read half of wuji-cycle.sh).
#   scripts/wuji-pull.sh OUT_DIR [WAIT_SECONDS]
# For a boot that outlived wuji-cycle.sh's limit: waits up to WAIT_SECONDS (default 1200) for Android, then pulls the console
# mirror (/data/unixnu/wuji-con.img) and the BootLog file (/data/unixnu/wuji-log.img) raw with pinfile and decodes the mirror.
# Needs adb root (su) on Android. Reads only.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${1:?usage: wuji-pull.sh OUT_DIR [WAIT_SECONDS]}
WAIT=${2:-1200}
mkdir -p "$OUT"
log() { echo "$(date +%H:%M:%S) $*" | tee -a "$OUT/pull.log"; }
start=$(date +%s); serial=""
while [ $(( $(date +%s) - start )) -lt "$WAIT" ]; do
  serial=$(adb devices | awk 'NR > 1 && $2 == "device" { print $1; exit }')
  [ -n "$serial" ] && break
  sleep 5
done
[ -n "$serial" ] || { log "no Android device within ${WAIT}s"; exit 5; }
log "Android up ($(( $(date +%s) - start ))s); waiting for boot completion"
adb -s "$serial" wait-for-device
for _ in $(seq 1 120); do
  [ "$(adb -s "$serial" shell getprop sys.boot_completed 2>/dev/null | tr -d '\r')" = "1" ] && break; sleep 2
done
adb -s "$serial" exec-out "su -c '/data/local/tmp/pinfile rawread /data/unixnu/wuji-con.img /dev/block/by-name/userdata 2>/dev/null'" > "$OUT/con.bin"
adb -s "$serial" exec-out "su -c '/data/local/tmp/pinfile rawread /data/unixnu/wuji-log.img /dev/block/by-name/userdata 2>/dev/null'" > "$OUT/log.bin"
python3 "$HERE/wuji-log-read.py" "$OUT/con.bin" "$OUT/console-wuji.txt" > "$OUT/con-header.json" 2>/dev/null || true
log "console mirror $(cat "$OUT/con-header.json" 2>/dev/null); $(wc -c < "$OUT/console-wuji.txt" 2>/dev/null | tr -d ' ') bytes"
ended=$(grep -a -o 'wuji-autoreset: [^;]*' "$OUT/console-wuji.txt" 2>/dev/null | grep -v armed | tail -1 || true)
log "reset: ${ended:-none}"
echo "$OUT"
