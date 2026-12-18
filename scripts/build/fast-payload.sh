#!/usr/bin/env bash
# Boot-argument / ADT-only change: rebuild only the payload and splice it into the existing boot.img of the last package27.sh
# build (no kernel, firmware or package steps). Same payload arguments as package27.sh's "payload repack" step.
#   DEVICE_DIR=<worktree> [WUJI_GPU_ADDON=<addon dir>] [WUJI_GOP_DIR=...] bash scripts/build/fast-payload.sh
# Not verified on the current tree (the old copy predates the Data seed and the addon); prefer a full package27.sh run when unsure.
set -euo pipefail
S=$(cd "$(dirname "$0")" && pwd); . "$S/env.sh"
# The seed as package27.sh takes it (never printed).
if [ -z "${UNIXNU_UNIQUE_CHIP_ID:-}" ]; then . "$WUJI_REPO/scripts/wuji-seed.sh" --env; fi
export UNIXNU_UNIQUE_CHIP_ID=${UNIXNU_UNIQUE_CHIP_ID:-0000000000000001}
cd "${DEVICE_DIR:-$WUJI_REPO}"
P=$WUJI_PROFILE; O=../UniXNU/out/wuji/$P/wuji_ipados27
TRUST=(--trust-cache "$WUJI_STATE_DIR/wuji-$WUJI_OS_BUILD-trustcache.bundle")
SM8550=$(ls -d ../UniXNU/out/feeds/UniXNU-sm8550-common-*/kits/Sm8550Platform 2>/dev/null | head -1)
LOCAL=(); [ -n "$SM8550" ] && LOCAL=(--local-module "kit:Sm8550Platform=$(cd "$SM8550" && pwd)")
[ -n "${WUJI_GOP_DIR:-}" ] && LOCAL+=(--local-module "driver:GopFramebuffer=$WUJI_GOP_DIR")
[ -n "${WUJI_GPU_ADDON:-}" ] && TRUST=(--owner-trust-cache "$WUJI_GPU_ADDON/owner-trust.bundle" --gpu-addon "$WUJI_GPU_ADDON/gpuaddon.bin")
for arg in ${WUJI_KERNEL_ARGS:-}; do LOCAL+=(--kernel-arg "$arg"); done
SEED=${WUJI_DATA_SEED:-$WUJI_HOME/seed/wuji-data-$WUJI_OS_BUILD.dbr}
python3 ../UniXNU/unixnu payload -D . --os $P --uefi ../uefi-wuji --kernel $O/kernel/kernel.macho "${TRUST[@]}" "${LOCAL[@]}" --data-ramdisk "$SEED" --skip-setup
python3 scripts/fix-wuji-prelink.py --splice $O/boot/boot.img $O/payload/payload.img
shasum -a 256 $O/boot/boot.img
