# Sourced by wuji-cycle.sh and wuji-pull.sh: raw access to wuji's log regions on the tablet, from Android (needs su).
# Two layouts:
#   partition (patch 0088, wuji-part=unixnu): the regions are block ranges of /dev/block/by-name/unixnu given by the
#     layout.json of scripts/wuji-partition.py layout (WUJI_LAYOUT, default ~/code/unixnu/build-state/unixnu-part/layout.json
#     when that file exists). Read and written with dd, 4 KiB blocks.
#   pinned files (wuji-vud.py / wuji-map.py): /data/unixnu/wuji-{con,log,export}.img read below the encryption layer with
#     pinfile (WUJI_LAYOUT=pinned, or no layout file).
# Regions: con (kernel console mirror), log (BootLog's window), export (BootLog's export region).
# Root on Android: su where it is on the PATH, else Magisk's own binary (HyperOS + Magisk 31: no su on the shell's PATH).
# store_su SERIAL sets WUJI_SU once per run (the cycle and pull scripts call it); WUJI_SU may also be set by the caller.
store_su() {
  [ -n "${WUJI_SU:-}" ] && return
  WUJI_SU=$(adb -s "$1" shell 'command -v su >/dev/null && echo su || echo /debug_ramdisk/magisk su' | tr -d '\r')
  export WUJI_SU
}
WUJI_LAYOUT=${WUJI_LAYOUT:-$HOME/code/unixnu/build-state/unixnu-part/layout.json}
store_mode() { [ "$WUJI_LAYOUT" != pinned ] && [ -f "$WUJI_LAYOUT" ] && echo partition || echo pinned; }
# store_range NAME -> "FIRST BLOCKS" in the partition
store_range() {
  python3 - "$WUJI_LAYOUT" "$1" <<'PY'
import json, sys
l = json.load(open(sys.argv[1])); n = sys.argv[2]
blocks = {'con': 8192, 'log': 8192, 'export': 65536}[n]
print(l[n + '_first'], blocks)
PY
}
# store_read SERIAL NAME: the whole region to stdout
store_read() {
  if [ "$(store_mode)" = partition ]; then
    set -- "$1" $(store_range "$2")
    adb -s "$1" exec-out "$WUJI_SU -c 'dd if=/dev/block/by-name/unixnu bs=4096 skip=$2 count=$3 2>/dev/null'"
  else
    adb -s "$1" exec-out "$WUJI_SU -c '/data/local/tmp/pinfile rawread /data/unixnu/wuji-$2.img /dev/block/by-name/userdata 2>/dev/null'"
  fi
}
# store_read_at SERIAL NAME OFFSET LENGTH: LENGTH bytes at byte OFFSET of the region to stdout
store_read_at() {
  if [ "$(store_mode)" = partition ]; then
    local s=$1 off=$3 len=$4 first blocks
    read -r first blocks < <(store_range "$2")
    local b0=$(( off / 4096 )) skip=$(( off % 4096 ))
    local n=$(( (skip + len + 4095) / 4096 ))
    adb -s "$s" exec-out "$WUJI_SU -c 'dd if=/dev/block/by-name/unixnu bs=4096 skip=$(( first + b0 )) count=$n 2>/dev/null'" |
      tail -c +$(( skip + 1 )) | head -c "$len"
  else
    adb -s "$1" exec-out "$WUJI_SU -c '/data/local/tmp/pinfile rawreadat /data/unixnu/wuji-$2.img /dev/block/by-name/userdata $3 $4 2>/dev/null'"
  fi
}
# store_clear0 SERIAL NAME ZERO4K_ON_DEVICE: zero block 0 of the region; prints the sha256 of block 0 afterwards
store_clear0() {
  if [ "$(store_mode)" = partition ]; then
    local first blocks; read -r first blocks < <(store_range "$2")
    adb -s "$1" shell "$WUJI_SU -c 'dd if=$3 of=/dev/block/by-name/unixnu bs=4096 seek=$first count=1 conv=notrunc,fsync 2>/dev/null'"
  else
    local old; old=$(store_read_at "$1" "$2" 0 4096 | shasum -a 256 | cut -c1-64)
    adb -s "$1" shell "$WUJI_SU -c '/data/local/tmp/pinfile rawwriteat /data/unixnu/wuji-$2.img /dev/block/by-name/userdata 0 $old --yes < $3'"
  fi
  store_read_at "$1" "$2" 0 4096 | shasum -a 256 | cut -c1-64
}
