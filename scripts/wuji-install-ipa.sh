#!/bin/bash
# SPDX-License-Identifier: MIT
# Install a decrypted / self-built IPA on wuji (AppSync image, wuji-f 0x20000000, paired over USB).
# installd still requires an application-identifier entitlement; IPAs without one are re-signed ad hoc
# with their existing entitlements plus application-identifier = WUJI000000.<bundle id>.
# Usage: scripts/wuji-install-ipa.sh <app.ipa>
# Optional: WUJI_UDID=<udid> targets that device with ideviceinstaller -u.
set -euo pipefail
IPA=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
command -v ideviceinstaller >/dev/null || { echo "brew install ideviceinstaller"; exit 1; }
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
cd "$W"; unzip -q "$IPA"
APP=$(ls -d Payload/*.app | head -1)
BID=$(/usr/libexec/PlistBuddy -c 'Print :CFBundleIdentifier' "$APP/Info.plist")
codesign -d --entitlements :- "$APP" > ent.plist 2>/dev/null || true
[ -s ent.plist ] || printf '<?xml version="1.0" encoding="UTF-8"?><plist version="1.0"><dict/></plist>' > ent.plist
if ! /usr/libexec/PlistBuddy -c 'Print :application-identifier' ent.plist >/dev/null 2>&1; then
  /usr/libexec/PlistBuddy -c "Add :application-identifier string WUJI000000.$BID" ent.plist
  /usr/libexec/PlistBuddy -c 'Add :com.apple.developer.team-identifier string WUJI000000' ent.plist 2>/dev/null || true
  echo "adding application-identifier WUJI000000.$BID"
  # Inner code first (frameworks, dylibs, extensions), then the app itself.
  find "$APP" -depth \( -name '*.framework' -o -name '*.dylib' -o -name '*.appex' \) -print0 |
    while IFS= read -r -d '' f; do codesign -f -s - "$f" >/dev/null 2>&1 || true; done
  codesign -f -s - --entitlements ent.plist "$APP"
  rm -f "$W/out.ipa"; zip -qr "$W/out.ipa" Payload; IPA="$W/out.ipa"
fi
IDEVICE_OPTS=()
[ -n "${WUJI_UDID:-}" ] && IDEVICE_OPTS=(-u "$WUJI_UDID")
ideviceinstaller "${IDEVICE_OPTS[@]}" install "$IPA"
