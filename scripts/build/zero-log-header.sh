#!/usr/bin/env bash
# Clear block 0 (the BootLog header) of /data/unixnu/wuji-log.img, raw, only if it still holds what was read.
# Writes only the pinned file's first 4 KiB through pinfile's checked raw write (old SHA-256 must match). Tablet in Android, adb root.
# scripts/wuji-cycle.sh already does this for wuji-log.img and wuji-con.img before every cycle.
set -euo pipefail
export PATH=/opt/homebrew/bin:$PATH
F=/data/unixnu/wuji-log.img; DEV=/dev/block/by-name/userdata
TMP=$(mktemp -d); trap 'rm -rf "$TMP"' EXIT
OLD=$(adb exec-out "su -c '/data/local/tmp/pinfile rawreadat $F $DEV 0 4096 2>/dev/null'" | shasum -a 256 | cut -c1-64)
head -c 4096 /dev/zero > "$TMP/zero4k"; adb push "$TMP/zero4k" /data/local/tmp/zero4k >/dev/null
adb shell "su -c '/data/local/tmp/pinfile rawwriteat $F $DEV 0 $OLD --yes < /data/local/tmp/zero4k'" 2>&1 | tail -1
