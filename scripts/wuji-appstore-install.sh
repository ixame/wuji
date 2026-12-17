#!/bin/bash
# SPDX-License-Identifier: MIT
# Host-side App Store install pipeline for wuji, after ios-hyper's installerd flow:
#   ipatool download -> unfairplay setup/decrypt -> wuji AppSync installer.
# The Mac needs its own FairPlay enrollment snapshot (private, never committed).
#
# Usage: scripts/wuji-appstore-install.sh <bundle-id>
#
# Environment:
#   WUJI_ENROLLMENT               default: <unixnu>/secrets/enrollment.snapshot
#   WUJI_UNFAIRPLAY_MODEL_DIR     default: <unixnu>/secrets/unfairplay-model
#   UNFAIRPLAY                    default: <unixnu>/build-state/bin/unfairplay
#   IPATOOL                       default: ipatool in PATH
#   WUJI_UDID                     optional ideviceinstaller -u target
#   WUJI_APPSTORE_PLATFORM        default: ipad
#   WUJI_APPSTORE_PURCHASE=0      do not pass ipatool --purchase
#   WUJI_APPSTORE_KEEP=1          keep the temporary downloaded/decrypted IPA
#   WUJI_APPSTORE_LOCAL_IPA       decrypt this already-downloaded IPA instead of using ipatool
set -euo pipefail
umask 077

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
WUJI_HOME=${WUJI_HOME:-$(cd "$ROOT/.." && pwd)}
ENROLLMENT=${WUJI_ENROLLMENT:-$WUJI_HOME/secrets/enrollment.snapshot}
MODEL_DIR=${WUJI_UNFAIRPLAY_MODEL_DIR:-$WUJI_HOME/secrets/unfairplay-model}
UNFAIRPLAY=${UNFAIRPLAY:-$WUJI_HOME/build-state/bin/unfairplay}
IPATOOL=${IPATOOL:-ipatool}

usage() {
  sed -n '3,18p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
}

die() {
  printf 'wuji-appstore-install: %s\n' "$*" >&2
  exit 1
}

if [ "${1:-}" = -h ] || [ "${1:-}" = --help ] || [ "$#" -ne 1 ]; then
  usage
  exit "$([ "${1:-}" = -h ] || [ "${1:-}" = --help ] && echo 0 || echo 2)"
fi

BID=$1
[[ "$BID" =~ ^[A-Za-z0-9._-]+$ ]] || die "invalid bundle identifier"
[ -x "$UNFAIRPLAY" ] || UNFAIRPLAY=$(command -v unfairplay 2>/dev/null || true)
[ -n "$UNFAIRPLAY" ] && [ -x "$UNFAIRPLAY" ] || die "unfairplay not found; set UNFAIRPLAY or build it in build-state/bin"
command -v "$IPATOOL" >/dev/null 2>&1 || die "ipatool not found; install it (for example: brew install ipatool)"

if [ ! -f "$ENROLLMENT" ]; then
  cat >&2 <<EOF
wuji-appstore-install: no Mac FairPlay enrollment snapshot at:
  $ENROLLMENT

Create it once in a Terminal on the enrolled Mac (macOS prompts for the admin password):
  sudo "$UNFAIRPLAY" export-enrollment --output "$ENROLLMENT"
EOF
  exit 1
fi
chmod 600 "$ENROLLMENT" 2>/dev/null || true

if [ -z "${WUJI_APPSTORE_LOCAL_IPA:-}" ] && ! "$IPATOOL" --non-interactive auth info >/dev/null 2>&1; then
  echo "== ipatool login (interactive; it prompts for the Apple ID password and 2FA itself)"
  "$IPATOOL" auth login || die "ipatool auth login failed"
  "$IPATOOL" --non-interactive auth info >/dev/null 2>&1 || die "ipatool is still not signed in"
fi

mkdir -p "$MODEL_DIR"
chmod 700 "$MODEL_DIR"
mkdir -p "$WUJI_HOME/build-state"
WORK=$(mktemp -d "$WUJI_HOME/build-state/appstore.XXXXXX")
KEEP=${WUJI_APPSTORE_KEEP:-0}
cleanup() {
  if [ "$KEEP" = 1 ]; then
    printf 'kept work directory: %s\n' "$WORK" >&2
  else
    rm -rf "$WORK"
  fi
}
trap cleanup EXIT

DEC="$WORK/decrypted.ipa"
REPORT="$WORK/unfairplay-report.json"

if [ -n "${WUJI_APPSTORE_LOCAL_IPA:-}" ]; then
  ENC=$(cd "$(dirname "$WUJI_APPSTORE_LOCAL_IPA")" && pwd)/$(basename "$WUJI_APPSTORE_LOCAL_IPA")
  [ -s "$ENC" ] || die "WUJI_APPSTORE_LOCAL_IPA is not a readable IPA: $ENC"
  echo "== use local IPA $(basename "$ENC")"
else
  ENC="$WORK/encrypted.ipa"
  echo "== download $BID (${WUJI_APPSTORE_PLATFORM:-ipad})"
  IPATOOL_ARGS=(--non-interactive download --bundle-identifier "$BID" --platform "${WUJI_APPSTORE_PLATFORM:-ipad}" --output "$ENC")
  [ "${WUJI_APPSTORE_PURCHASE:-1}" = 1 ] && IPATOOL_ARGS+=(--purchase)
  "$IPATOOL" "${IPATOOL_ARGS[@]}"
  [ -s "$ENC" ] || die "ipatool produced no IPA"
fi

model_present() {
  [ -n "$(find "$MODEL_DIR" -mindepth 1 -print -quit 2>/dev/null)" ]
}

if ! model_present; then
  echo "== FairPlay model setup (one-time per enrollment)"
  if ! "$UNFAIRPLAY" setup --enrollment "$ENROLLMENT" --ipa "$ENC" --model-dir "$MODEL_DIR" \
      >"$WORK/setup.out" 2>"$WORK/setup.err"; then
    tail -30 "$WORK/setup.err" >&2 || true
    die "unfairplay setup failed"
  fi
  model_present || die "unfairplay setup produced no model"
fi

echo "== decrypt"
if ! "$UNFAIRPLAY" decrypt --input "$ENC" --output "$DEC" --report "$REPORT" \
    --model "$MODEL_DIR" --force >"$WORK/decrypt.out" 2>"$WORK/decrypt.err"; then
  tail -30 "$WORK/decrypt.err" >&2 || true
  die "unfairplay decrypt failed"
fi
[ -s "$DEC" ] || die "unfairplay produced no decrypted IPA"
unzip -tq "$DEC" >/dev/null || die "decrypted IPA is not a valid zip archive"

echo "== install on wuji through AppSync"
if [ -n "${WUJI_UDID:-}" ]; then
  WUJI_UDID=$WUJI_UDID "$ROOT/scripts/wuji-install-ipa.sh" "$DEC"
else
  "$ROOT/scripts/wuji-install-ipa.sh" "$DEC"
fi
echo "== done: $BID"
