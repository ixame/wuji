#!/bin/bash
# SPDX-License-Identifier: MIT
# Build the pinned unfairplay host tool on macOS. It uses a local Go toolchain
# (go in PATH, or <unixnu>/build-state/go/bin/go) and keeps all sources/output
# outside the device repository.
set -euo pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
WUJI_HOME=${WUJI_HOME:-$(cd "$ROOT/.." && pwd)}
REV=ff1743a2983a81f4b4f6dcd0742786b92f4bc524
SRC=${UNFAIRPLAY_SRC:-$WUJI_HOME/build-state/unfairplay}
OUT=${1:-$WUJI_HOME/build-state/bin/unfairplay}
GO=${GO:-$(command -v go 2>/dev/null || true)}
[ -n "$GO" ] || { [ -x "$WUJI_HOME/build-state/go/bin/go" ] && GO=$WUJI_HOME/build-state/go/bin/go; }
[ -n "$GO" ] || { echo "build-unfairplay-host: Go not found; brew install go or unpack it under build-state/go" >&2; exit 1; }
command -v git >/dev/null 2>&1 || { echo "build-unfairplay-host: git not found" >&2; exit 1; }

if [ ! -d "$SRC/.git" ]; then
  mkdir -p "$(dirname "$SRC")"
  git clone --filter=blob:none --no-checkout https://github.com/DrWhax/unfairplay.git "$SRC"
fi
git -C "$SRC" fetch --depth 1 origin "$REV" >/dev/null 2>&1 || true
git -C "$SRC" checkout --detach "$REV" >/dev/null
mkdir -p "$(dirname "$OUT")"

(cd "$SRC" && GOTOOLCHAIN=local GOCACHE="$WUJI_HOME/build-state/gocache" \
  GOPATH="$WUJI_HOME/build-state/gopath" "$GO" build -buildvcs=false -trimpath -ldflags='-s -w' \
  -o "$OUT" ./cmd/unfairplay)
chmod 755 "$OUT"
echo "unfairplay: $OUT ($("$OUT" --version 2>/dev/null | head -1))"
