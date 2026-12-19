#!/usr/bin/env bash
# Local mirror of wuji's .github/workflows/package.yml "Build UniXNU package" step for os = 27 (the OS profile of board.toml).
#
#   DEVICE_DIR=<worktree> [WUJI_GPU_ADDON=<addon dir>] [WUJI_GOP_DIR=<GopFramebuffer>] [QCA_BLUETOOTH_DIR=<QcaBluetooth>] \
#     NO_COLOR=1 bash scripts/build/package27.sh
#
# Output: ../UniXNU/out/wuji/$WUJI_PROFILE/wuji_ipados27/boot/boot.img, copied to $WUJI_BOOTS_DIR/<worktree>.img and, with
# WUJI_BOOT_OUT, to that path (use images/<label>/boot.img). Paths and defaults: scripts/build/env.sh. docs/HANDOFF.md section 3.
# The worktree must sit next to UniXNU/ and uefi-wuji/ (board.toml [package] unixnu = "../UniXNU").
set -euo pipefail
S=$(cd "$(dirname "$0")" && pwd)
. "$S/env.sh"
# One build at a time: every build writes ../UniXNU/out/wuji. mkdir is atomic; stale locks (dead pid) are taken over.
LOCK=$WUJI_BUILD_LOCK
[ "${1:-}" = --lock-path ] && { echo "$LOCK"; exit 0; }   # for wuji-seed.sh --reset, which holds the lock across its board.toml edit
if [ -n "${WUJI_BUILD_LOCK_HELD:-}" ] && [ "$(cat "$LOCK/pid" 2>/dev/null)" = "$WUJI_BUILD_LOCK_HELD" ]; then
  echo "== build lock held by the caller $WUJI_BUILD_LOCK_HELD for ${DEVICE_DIR:-$WUJI_REPO}"   # released by the caller
else
  while ! mkdir "$LOCK" 2>/dev/null; do
    pid=$(cat "$LOCK/pid" 2>/dev/null); if [ -n "$pid" ] && ! kill -0 "$pid" 2>/dev/null; then rm -rf "$LOCK"; continue; fi
    sleep 10
  done
  echo $$ > "$LOCK/pid"; trap 'rm -rf "$LOCK"' EXIT
  echo "== build lock taken by $$ for ${DEVICE_DIR:-$WUJI_REPO}"
fi
# Platform seed (UniXNU docs/porting/packaging.md, scripts/unixnu/payload.py:182): per device, never in a repository.
# The unit's own seed comes from the untracked secret file written by scripts/wuji-seed.sh (mode 600); without it the docs'
# example 0000000000000001 is used. Only "seed: device" or "seed: example" is printed, never the value.
SEED_FILE=${WUJI_SEED_FILE:-$WUJI_HOME/secrets/wuji-seed}
if [ -f "$SEED_FILE" ]; then
  [ "$(stat -f %Lp "$SEED_FILE")" = 600 ] || { chmod 600 "$SEED_FILE"; echo "== seed file mode set to 600"; }
  IFS= read -r seed_value < "$SEED_FILE" || true
  seed_value=${seed_value//[[:space:]]/}
  if ! [[ "$seed_value" =~ ^[0-9a-fA-F]{16}$ ]] || [[ "$seed_value" =~ ^0+$ ]]; then
    echo "== seed file $SEED_FILE is not 16 nonzero hex digits; rerun scripts/wuji-seed.sh" >&2; exit 1
  fi
  norm() { printf '%s' "${1#0x}" | tr 'A-F' 'a-f' | sed 's/^0*//'; }
  if [ -n "${UNIXNU_UNIQUE_CHIP_ID:-}" ] && [ "$(norm "$UNIXNU_UNIQUE_CHIP_ID")" != "$(norm "$seed_value")" ]; then
    echo "== UNIXNU_UNIQUE_CHIP_ID in the environment differs from the seed file; the seed file wins"
  fi
  export UNIXNU_UNIQUE_CHIP_ID=$seed_value; unset seed_value
  echo "seed: device"
  # Until the one Data-reset boot has run, an image with the new seed must not meet the old Data (its keybags are wrapped with
  # the old seed): only the reset variant (kernel_args with data-reset=1, built by wuji-seed.sh --reset) is built.
  if [ -f "$SEED_FILE.reset-pending" ] && [ -z "${WUJI_SEED_ALLOW_PENDING:-}" ] &&
     ! grep -q '"data-reset=1"' "${DEVICE_DIR:-$WUJI_REPO}/board.toml"; then
    echo "== the Data reset for the new seed has not run yet: build the reset image (scripts/wuji-seed.sh --reset), boot it once," >&2
    echo "   then scripts/wuji-seed.sh --reset-done (or set WUJI_SEED_ALLOW_PENDING=1 to build anyway)" >&2
    exit 1
  fi
elif [ -n "${UNIXNU_UNIQUE_CHIP_ID:-}" ] && [ "$(printf '%s' "${UNIXNU_UNIQUE_CHIP_ID#0x}" | sed 's/^0*//')" != 1 ]; then
  echo "seed: device"   # set by the caller (CI secret or an explicit export); no seed file on this machine
else
  export UNIXNU_UNIQUE_CHIP_ID=0000000000000001
  echo "seed: example"
fi
cd "${DEVICE_DIR:-$WUJI_REPO}"
# Test images only: WUJI_DROP_ARGS="name1 name2" leaves those board.toml kernel_args out of this one build (the command line is
# at its 1000-byte limit, so a test argument such as wuji-touch-swipe needs room). board.toml is edited under the build lock and
# restored byte for byte on exit, as wuji-seed.sh --reset does.
if [ -n "${WUJI_DROP_ARGS:-}" ]; then
  DROP_BACKUP=$(git rev-parse --path-format=absolute --git-path wuji-drop-board.toml)
  [ ! -e "$DROP_BACKUP" ] || { echo "== an earlier WUJI_DROP_ARGS build did not restore board.toml: cp '$DROP_BACKUP' board.toml" >&2; exit 1; }
  cp -p board.toml "$DROP_BACKUP"
  trap 'cp -p "$DROP_BACKUP" board.toml && rm -f "$DROP_BACKUP" && echo "== board.toml restored"; [ -z "${WUJI_BUILD_LOCK_HELD:-}" ] && rm -rf "$LOCK"' EXIT
  python3 -I - board.toml $WUJI_DROP_ARGS <<'PY'
import json, sys
path, drop = sys.argv[1], set(sys.argv[2:])
lines = open(path).read().split('\n')
at = [i for i, l in enumerate(lines) if l.startswith('kernel_args = [')]
if len(at) != 1:
    sys.exit('board.toml: expected one kernel_args line')
args = json.loads(lines[at[0]].split('=', 1)[1])
kept = [a for a in args if a.split('=', 1)[0] not in drop]
missing = drop - {a.split('=', 1)[0] for a in args}
if missing:
    sys.exit('WUJI_DROP_ARGS not in board.toml kernel_args: ' + ' '.join(sorted(missing)))
lines[at[0]] = 'kernel_args = ' + json.dumps(kept)
open(path, 'w').write('\n'.join(lines))
print('== dropped for this build: ' + ' '.join(a for a in args if a not in kept))
PY
fi
PROFILE=$WUJI_PROFILE
TC_STATIC=$WUJI_TC_STATIC
TC_SYS=$WUJI_TC_SYSTEM
if [ ! -f "$TC_STATIC" ] || [ ! -f "$TC_SYS" ]; then
  echo "== fetch IPSW trust caches"
  python3 ../UniXNU/unixnu fetch -D . --os "$PROFILE"
fi
BUNDLE="$WUJI_STATE_DIR/wuji-$WUJI_OS_BUILD-trustcache.bundle"
python3 ../UniXNU/scripts/bundle-ipsw-trust.py "$BUNDLE" "$TC_STATIC" "$TC_SYS"
# GPU addon (make-gpu-addon.py) with its owner trust bundle (IPSW caches + the plugin's CDHashes), as build-boot-runtime.py pairs them.
TRUST=(--trust-cache "$BUNDLE")
# Sm8550Platform (Adreno740's dependency) is a git kit whose files sit under kits/Sm8550Platform of its repository; sheng gets it
# from its SoC source, wuji (sm8850) names the subdirectory.
SM8550=$(ls -d ../UniXNU/out/feeds/UniXNU-sm8550-common-*/kits/Sm8550Platform 2>/dev/null | head -1)
LOCAL=(); [ -n "$SM8550" ] && LOCAL=(--local-module "kit:Sm8550Platform=$(cd "$SM8550" && pwd)")
# Private copy so a dependency sync cannot undo the optimization or change other boards.
export UNIXNU_CORECRYPTO_JOBS=${UNIXNU_CORECRYPTO_JOBS:-8}
if [ "${WUJI_FAST_PRELINK:-1}" = 1 ]; then
  PRELINK=$(python3 "$S/prelink-kit.py" ../UniXNU/kits/XnuPrelink "$WUJI_STATE_DIR" "$S/../../patches/build/prelink-once.patch")
  LOCAL+=(--local-module "kit:XnuPrelink=$PRELINK")
fi
# GopFramebuffer main f39d82b (PR #15, display standby hooks) until the catalog pin moves past 2bb3503
[ -n "${WUJI_GOP_DIR:-}" ] && LOCAL+=(--local-module "driver:GopFramebuffer=$WUJI_GOP_DIR")
if [ -n "${WUJI_GPU_ADDON:-}" ]; then
  TRUST=(--owner-trust-cache "$WUJI_GPU_ADDON/owner-trust.bundle" --gpu-addon "$WUJI_GPU_ADDON/gpuaddon.bin")
fi
# Per-unit boot arguments that stay out of git (wuji-map=<block> from scripts/wuji-map.py): WUJI_KERNEL_ARGS="a=1 b=2"
for arg in ${WUJI_KERNEL_ARGS:-}; do LOCAL+=(--kernel-arg "$arg"); done
echo "== package.sh"
SEED=${WUJI_DATA_SEED:-$WUJI_HOME/seed/wuji-data-$WUJI_OS_BUILD.dbr}
scripts/package.sh --os "$PROFILE" --uefi ../uefi-wuji "${TRUST[@]}" "${LOCAL[@]}" --data-ramdisk "$SEED" --skip-setup
OUT_DIR="../UniXNU/out/wuji/$PROFILE/wuji_ipados27"
echo "== fix-wuji-prelink"
python3 scripts/fix-wuji-prelink.py "$OUT_DIR/kernel/kernel.macho"
echo "== payload repack"
python3 ../UniXNU/unixnu payload -D . --os "$PROFILE" --uefi ../uefi-wuji --kernel "$OUT_DIR/kernel/kernel.macho" "${TRUST[@]}" "${LOCAL[@]}" --data-ramdisk "$SEED" --skip-setup
echo "== splice"
python3 scripts/fix-wuji-prelink.py --splice "$OUT_DIR/boot/boot.img" "$OUT_DIR/payload/payload.img"
ls -la "$OUT_DIR/boot/boot.img" "$OUT_DIR/payload/payload.img" "$OUT_DIR/kernel/kernel.macho"
shasum -a 256 "$OUT_DIR/boot/boot.img" "$OUT_DIR/kernel/kernel.macho"
# Copy the image while the lock is held, so a second build cannot overwrite it first (WUJI_BOOT_NAME: the reset variant of
# wuji-seed.sh --reset gets its own name, so boots/<worktree>.img is never the Data-reset image)
mkdir -p "$WUJI_BOOTS_DIR"; cp "$OUT_DIR/boot/boot.img" "$WUJI_BOOTS_DIR/${WUJI_BOOT_NAME:-$(basename "${DEVICE_DIR:-$WUJI_REPO}")}.img"
if [ -n "${WUJI_BOOT_OUT:-}" ]; then mkdir -p "$(dirname "$WUJI_BOOT_OUT")"; cp "$OUT_DIR/boot/boot.img" "$WUJI_BOOT_OUT"; fi
exit 0
