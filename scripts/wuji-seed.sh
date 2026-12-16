#!/usr/bin/env bash
# The platform seed of this unit (UniXNU docs/porting/packaging.md "The platform seed ... is not stored in any repository";
# scripts/unixnu/payload.py: UNIXNU_UNIQUE_CHIP_ID, a nonzero u64 in hex). As erhai does, the seed is the unit's Qualcomm chip
# serial: /sys/devices/soc0/serial_number, read once from Android over adb, read-only. It goes to an untracked file outside every
# repository (mode 600) and is never printed. The seed keys /chosen/unique-chip-id, so it changes the AppleKeyStore wrapping key,
# the SoftwareAES keys, IOPlatformUUID/UDID, the Wi-Fi MAC and the Bluetooth address: the first boot with a new seed must start
# Data over (data-reset=1), once.
#
#   scripts/wuji-seed.sh               device in Android: read the serial, write the seed file, mark the Data reset pending
#   scripts/wuji-seed.sh --from-file F the same from a serial already read into F (decimal or 0x hex, mode 600): no adb
#   scripts/wuji-seed.sh --status      seed: device|example, and whether the Data reset is still pending
#   scripts/wuji-seed.sh --reset       build the one-boot Data-reset image (WUJI_PACKAGE, default scripts/build/package27.sh)
#   scripts/wuji-seed.sh --reset-done  after that one boot: clear the pending mark, so normal images build again
#   scripts/wuji-seed.sh --build       build the normal image with the seed exported (WUJI_PACKAGE, default scripts/build/package27.sh)
#   . scripts/wuji-seed.sh --env       (sourced, bash or zsh) export UNIXNU_UNIQUE_CHIP_ID from the seed file, silently
#
# Environment: WUJI_SEED_FILE (default ~/code/unixnu/secrets/wuji-seed), ANDROID_SERIAL (several adb devices),
# WUJI_PACKAGE (default scripts/build/package27.sh), WUJI_RESET_OUT (reset image, default ~/code/unixnu/images/seed-reset/boot.img),
# WUJI_RESET_AUTORESET (wuji-autoreset of the reset boot, default 1500 as the apfs-94 migration boot),
# WUJI_RESET_DROP (arguments the reset boot leaves out for room, default "log-audio offline-hid-auto-home wdma"),
# WUJI_RESET_MIGRATION=0 (leave out sheng-rerun-migration=1), WUJI_RESET_F (wuji-f of the reset boot; default: the board's).

# ---- sourced: export only (no set -e, no exit: this runs in the caller's shell)
wuji_seed_sourced=0
if [ -n "${ZSH_EVAL_CONTEXT:-}" ]; then case $ZSH_EVAL_CONTEXT in *:file*) wuji_seed_sourced=1 ;; esac
elif [ -n "${BASH_SOURCE:-}" ] && [ "${BASH_SOURCE[0]}" != "$0" ]; then wuji_seed_sourced=1; fi
if [ "$wuji_seed_sourced" = 1 ]; then
  unset wuji_seed_sourced
  if [ "${1:-}" != "--env" ]; then echo "wuji-seed.sh: only --env may be sourced" >&2; return 2; fi
  wuji_seed_file=${WUJI_SEED_FILE:-$HOME/code/unixnu/secrets/wuji-seed}
  if [ -f "$wuji_seed_file" ] && IFS= read -r UNIXNU_UNIQUE_CHIP_ID < "$wuji_seed_file" &&
     printf '%s' "$UNIXNU_UNIQUE_CHIP_ID" | grep -Eq '^[0-9a-fA-F]{16}$' &&
     ! printf '%s' "$UNIXNU_UNIQUE_CHIP_ID" | grep -Eq '^0+$'; then
    export UNIXNU_UNIQUE_CHIP_ID; echo "seed: device"
  else
    unset UNIXNU_UNIQUE_CHIP_ID; echo "seed: example (no valid seed file)"
  fi
  unset wuji_seed_file; return 0
fi
unset wuji_seed_sourced

set -euo pipefail
umask 077
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
SEED_FILE=${WUJI_SEED_FILE:-$HOME/code/unixnu/secrets/wuji-seed}
PENDING=$SEED_FILE.reset-pending
PY=/opt/homebrew/bin/python3.12; [ -x "$PY" ] || PY=python3
die() { echo "wuji-seed: $*" >&2; exit 1; }

seed_valid() { [ -f "$SEED_FILE" ] && "$PY" -I - "$SEED_FILE" <<'PY'
import re, sys
v = open(sys.argv[1]).read().strip()
sys.exit(0 if re.fullmatch(r'[0-9a-fA-F]{16}', v) and int(v, 16) else 1)
PY
}

status() {
  if seed_valid; then echo "seed: device"; else echo "seed: example"; fi
  if [ -f "$PENDING" ]; then echo "data reset: pending (build --reset, boot it once, then --reset-done)"; else echo "data reset: not pending"; fi
}

# ---- read the serial from Android, read-only
read_seed() {
  command -v adb >/dev/null || die "adb not found"
  local n; n=$(adb devices | awk 'NR>1 && $2=="device"' | wc -l | tr -d ' ')
  [ -n "${ANDROID_SERIAL:-}" ] || [ "$n" = 1 ] || die "need exactly one Android device in adb (found $n; set ANDROID_SERIAL)"
  [ "$(adb get-state 2>/dev/null)" = device ] || die "the tablet is not in Android (adb state is not 'device'); boot Android first"
  [ "$(adb shell getprop sys.boot_completed | tr -d '\r')" = 1 ] || die "Android has not finished booting"
  local soc dev
  soc=$(adb shell getprop ro.soc.model | tr -d '\r'); dev=$(adb shell getprop ro.product.device | tr -d '\r')
  case "$soc $dev" in
    *SM8850*|*TB324*|*wuji*|*Wuji*) echo "android: $soc ok" ;;
    *) [ -n "${WUJI_SEED_FORCE:-}" ] || die "this is not wuji (ro.soc.model '$soc'); set WUJI_SEED_FORCE=1 to override" ;;
  esac
  # The serial goes from adb's stdout straight into the converter's stdin: never into argv, a log or the terminal. The second
  # read (su, still only cat) is for a build where the shell user cannot read soc0.
  local raw
  raw=$(adb shell cat /sys/devices/soc0/serial_number 2>/dev/null | tr -d '\r\n ') || raw=
  if ! printf '%s' "$raw" | grep -Eq '^(0x[0-9a-fA-F]+|[0-9]+)$'; then
    raw=$(adb shell "su -c 'cat /sys/devices/soc0/serial_number'" 2>/dev/null | tr -d '\r\n ') || raw=
  fi
  printf '%s' "$raw" | grep -Eq '^(0x[0-9a-fA-F]+|[0-9]+)$' ||
    die "could not read /sys/devices/soc0/serial_number (as shell or su); no seed written"
  printf '%s' "$raw" | write_seed
  unset raw
}

# ---- the serial (decimal or 0x hex) on stdin -> the seed file; never argv, a log or the terminal
write_seed() {
  mkdir -p "$(dirname "$SEED_FILE")"; chmod 700 "$(dirname "$SEED_FILE")"
  local result
  result=$("$PY" -I -c '
import os, sys, tempfile
raw = sys.stdin.read().strip()
value = int(raw, 16) if raw.lower().startswith("0x") else int(raw, 10)
if not 0 < value < 1 << 64:
    sys.exit("the SoC serial is zero or wider than 64 bits; no seed written")
seed = f"{value:016x}"          # the 16 hex digits UNIXNU_UNIQUE_CHIP_ID takes (payload.py parses it as hex)
path = sys.argv[1]
old = None
if os.path.exists(path):
    old = open(path).read().strip().lower()
fd, tmp = tempfile.mkstemp(dir=os.path.dirname(path), prefix=".wuji-seed.")
with os.fdopen(fd, "w") as f:
    f.write(seed + "\n")
os.chmod(tmp, 0o600)
os.replace(tmp, path)
print("unchanged" if old == seed else ("changed" if old else "new"))
' "$SEED_FILE")
  chmod 600 "$SEED_FILE"
  case "$result" in
    unchanged) echo "seed file: unchanged ($SEED_FILE)" ;;
    new|changed)
      : > "$PENDING"
      echo "seed file: $result ($SEED_FILE, mode 600); the Data reset is now pending" ;;
    *) die "converter failed" ;;
  esac
  status
}

# ---- a serial read earlier (for example ~/code/unixnu/secrets/wuji-soc-serial): converted the same way, no adb
seed_from_file() {
  local src=${1:-}
  [ -n "$src" ] && [ -f "$src" ] || die "--from-file needs the path of a file holding the SoC serial"
  [ "$(stat -f %Lp "$src")" = 600 ] || die "$src is not mode 600; chmod 600 it first"
  tr -d '\r\n ' < "$src" | grep -Eq '^(0x[0-9a-fA-F]+|[0-9]+)$' || die "$src does not hold one decimal or 0x hex serial; no seed written"
  mkdir -p "$(dirname "$SEED_FILE")"; chmod 700 "$(dirname "$SEED_FILE")"
  tr -d '\r\n ' < "$src" | write_seed
}

# The one build lock package27.sh takes (it prints its path with --lock-path). The reset build holds it from before its board.toml
# edit until the restore, so no other build of this worktree can pick up data-reset=1 (and be copied as boots/<worktree>.img), and the
# edit never lands under a build already running.
LOCK=
lock_take() {
  LOCK=$(bash "$1" --lock-path 2>/dev/null) && [ -n "$LOCK" ] || die "$1 has no --lock-path (update package27.sh)"
  local pid
  while ! mkdir "$LOCK" 2>/dev/null; do
    pid=$(cat "$LOCK/pid" 2>/dev/null); if [ -n "$pid" ] && ! kill -0 "$pid" 2>/dev/null; then rm -rf "$LOCK"; continue; fi
    echo "wuji-seed: waiting for the build lock (pid ${pid:-?})"; sleep 10
  done
  echo $$ > "$LOCK/pid"
}
lock_drop() { [ -n "$LOCK" ] && [ "$(cat "$LOCK/pid" 2>/dev/null)" = $$ ] && rm -rf "$LOCK"; LOCK=; }

run_package() {   # $1: boot name; the rest: env assignments
  local pkg=${WUJI_PACKAGE:-$ROOT/scripts/build/package27.sh}
  [ -n "$pkg" ] && [ -f "$pkg" ] || die "set WUJI_PACKAGE to the local package27.sh"
  seed_valid || die "no valid seed file at $SEED_FILE: run scripts/wuji-seed.sh with the tablet in Android first"
  local name=$1; shift
  UNIXNU_UNIQUE_CHIP_ID=$(tr -d '[:space:]' < "$SEED_FILE") DEVICE_DIR="$ROOT" WUJI_BOOT_NAME="$name" env "$@" bash "$pkg"
}

# ---- the one-boot Data-reset variant: board.toml kernel_args edited for this build only, restored byte for byte afterwards
reset_build() {
  local board=$ROOT/board.toml backup
  backup=$(cd "$ROOT" && git rev-parse --path-format=absolute --git-path wuji-seed-board.toml)
  [ ! -e "$backup" ] || die "an earlier --reset did not restore board.toml; check it, then: cp '$backup' '$board' && rm '$backup'"
  [ -f "$PENDING" ] || echo "wuji-seed: note: no Data reset is pending (the seed did not change); building the reset image anyway"
  local pkg=${WUJI_PACKAGE:-$ROOT/scripts/build/package27.sh}
  [ -n "$pkg" ] && [ -f "$pkg" ] || die "set WUJI_PACKAGE to the local package27.sh"
  seed_valid || die "no valid seed file at $SEED_FILE: run scripts/wuji-seed.sh with the tablet in Android first"
  trap 'lock_drop' EXIT
  lock_take "$pkg"
  cp -p "$board" "$backup"
  trap '{ cp -p "'"$backup"'" "'"$board"'" && cmp -s "'"$backup"'" "'"$board"'" && rm -f "'"$backup"'" && echo "== board.toml restored"; }; lock_drop' EXIT
  trap 'exit 130' INT TERM HUP
  "$PY" -I - "$board" <<'PY'
import json, os, re, sys
path = sys.argv[1]
lines = open(path).read().split('\n')
at = [i for i, l in enumerate(lines) if l.startswith('kernel_args = [')]
if len(at) != 1:
    sys.exit('board.toml: expected one kernel_args line')
args = json.loads(lines[at[0]].split('=', 1)[1])
drop = os.environ.get('WUJI_RESET_DROP', 'log-audio offline-hid-auto-home wdma').split()
sets = ['data-reset=1', f"wuji-autoreset={os.environ.get('WUJI_RESET_AUTORESET', '1500')}"]
if os.environ.get('WUJI_RESET_MIGRATION', '1') != '0':
    sets.append('sheng-rerun-migration=1')     # 0050 (aston): rebuild the app/group containers the reset drops (as apfs-94)
if os.environ.get('WUJI_RESET_F'):
    sets.append(f"wuji-f={os.environ['WUJI_RESET_F']}")
name = lambda a: a.split('=', 1)[0]
args = [a for a in args if name(a) not in drop]
for s in sets:
    hit = [i for i, a in enumerate(args) if name(a) == name(s)]
    if hit:
        args[hit[0]] = s
    else:   # beside data-persist, where the reset belongs
        k = next((i + 1 for i, a in enumerate(args) if name(a) == 'data-persist'), len(args))
        args.insert(k, s)
for a in args:
    if not re.fullmatch(r'[A-Za-z0-9_.\-]+(=[A-Za-z0-9_.,/\-:=]+)?', a):
        sys.exit(f'unsupported kernel argument: {a}')
line = ' '.join(args)
if len(line) > 1000:      # scripts/unixnu/payload.py check_args: DarwinBoot's 1024-byte buffer
    sys.exit(f'reset command line is {len(line)} bytes (limit 1000): add names to WUJI_RESET_DROP')
lines[at[0]] = 'kernel_args = ' + json.dumps(args)
open(path, 'w').write('\n'.join(lines))
print(f'== reset kernel_args: {len(line)} bytes; dropped {",".join(drop) or "-"}; set {" ".join(sets)}')
PY
  local out=${WUJI_RESET_OUT:-$HOME/code/unixnu/images/seed-reset/boot.img}
  mkdir -p "$(dirname "$out")"
  run_package "$(basename "$ROOT")-DATA-RESET" WUJI_BOOT_OUT="$out" WUJI_BUILD_LOCK_HELD=$$
  echo "== Data-reset image: $out (boot it ONCE; every boot of it erases Data again)"
}

case "${1:-}" in
  "") read_seed ;;
  --from-file) seed_from_file "${2:-}" ;;
  --status) status ;;
  --reset) reset_build ;;
  --reset-done) rm -f "$PENDING"; status ;;
  --build) run_package "$(basename "$ROOT")" ;;
  --env) die "--env must be sourced: . scripts/wuji-seed.sh --env" ;;
  -h|--help) sed -n '2,25p' "$0" ;;
  *) die "unknown option $1 (see --help)" ;;
esac
