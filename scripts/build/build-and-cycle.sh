#!/usr/bin/env bash
# build-and-cycle.sh LABEL RUNS: package27.sh, copy to $WUJI_HOME/images/LABEL/boot.img, then RUNS unattended RAM-boot cycles
# (scripts/wuji-cycle.sh) into $WUJI_HOME/captures/LABEL-<n>; stops when the device does not come back.
#   WUJI_W     the worktree to build (default: this repository)
#   LIMIT      seconds wuji-cycle.sh waits for Android (default 900; set it to wuji-autoreset + ~180 s)
# Other variables (WUJI_GPU_ADDON, WUJI_GOP_DIR, QCA_BLUETOOTH_DIR, ...) pass through to package27.sh.
set -uo pipefail
S=$(cd "$(dirname "$0")" && pwd); . "$S/env.sh"
L=${1:?label}; RUNS=${2:-1}; W=${WUJI_W:-$WUJI_REPO}; cd "$W"
LOGDIR=$WUJI_STATE_DIR/logs; mkdir -p "$LOGDIR"
DEVICE_DIR=$W NO_COLOR=1 bash "$S/package27.sh" 2>&1 | perl -MPOSIX -pe '$|=1; print strftime("%H:%M:%S ", localtime)' > "$LOGDIR/package-$L.log"; rc=${PIPESTATUS[0]}
echo "build exit=$rc (log $LOGDIR/package-$L.log)"; [ $rc = 0 ] || { tail -40 "$LOGDIR/package-$L.log"; exit 1; }
O=$W/../UniXNU/out/wuji/ipados-27.0.1-24A446/wuji_ipados27
for t in armcpu-ipi-clearpend wuji-early-watchdog sheng-exc sheng_idle_sigp; do echo "$t in kernel: $(strings -a "$O/kernel/kernel.macho" | grep -c -- "$t")"; done
D=$WUJI_HOME/images/$L; mkdir -p "$D"; cp "$WUJI_BOOTS_DIR/$(basename "$W").img" "$D/boot.img"
for n in $(seq 1 "$RUNS"); do
  C=$WUJI_HOME/captures/$L-$n
  scripts/wuji-cycle.sh "$D/boot.img" "${LIMIT:-900}" "$C" > "$C.out" 2>&1; rc=$?
  echo "run $n: exit $rc; $(grep -o 'Android back after [0-9]*s' "$C/cycle.log"); con $(cut -c1-200 "$C/con-header.json" 2>/dev/null)"
  grep -a -o 'sheng-exc.*\|wuji-early-watchdog: .*\|wuji-clear-sigp: .*\|wuji-autoreset: timeout.*' "$C/console-wuji.txt" 2>/dev/null
  grep -a 'THERMAL' "$C/console-wuji.txt" 2>/dev/null | head -2
  [ $rc = 5 ] && { echo "device did not return; stopping"; break; }
done
exit 0
