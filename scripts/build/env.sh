# shellcheck shell=bash
# Host environment for the wuji local build/test scripts (sourced by package27.sh, fast-payload.sh, build-and-cycle.sh).
# Every path has a default under ~/code/unixnu and can be overridden from the environment.
#
#   WUJI_HOME        the work root holding UniXNU/, uefi-wuji/, refs/, captures/, images/, secrets/, seed/ (default ~/code/unixnu)
#   WUJI_STATE_DIR   build state outside git: the trust-cache bundle, the build lock, boots/ (default $WUJI_HOME/build-state)
#   WUJI_BOOTS_DIR   where package27.sh copies boots/<worktree>.img (default $WUJI_STATE_DIR/boots)
#   WUJI_BUILD_LOCK  the one build lock (every build writes ../UniXNU/out/wuji; default $WUJI_STATE_DIR/wuji-build.lock)
#   WUJI_PYTHON      the python3 the UniXNU tools run with (needs >= 3.11 for tomllib; default /opt/homebrew/bin/python3.12)
#   UNIXNU_IPSW      local IPSW of the selected OS profile (scripts/unixnu/ipsw.py --ipsw); default: found under ~/Downloads
#   WUJI_PROFILE, WUJI_OS_BUILD, WUJI_OS_VERSION, WUJI_TC_STATIC, WUJI_TC_SYSTEM: from board.toml os_profile (scripts/build/os_env.py)
_wuji_env_dir=$(cd "$(dirname "${BASH_SOURCE[0]:-$0}")" && pwd)
export WUJI_REPO=${WUJI_REPO:-$(cd "$_wuji_env_dir/../.." && pwd)}
export WUJI_HOME=${WUJI_HOME:-$HOME/code/unixnu}
export WUJI_STATE_DIR=${WUJI_STATE_DIR:-$WUJI_HOME/build-state}
export WUJI_BOOTS_DIR=${WUJI_BOOTS_DIR:-$WUJI_STATE_DIR/boots}
export WUJI_BUILD_LOCK=${WUJI_BUILD_LOCK:-$WUJI_STATE_DIR/wuji-build.lock}
mkdir -p "$WUJI_STATE_DIR" "$WUJI_BOOTS_DIR"

if [ -x /opt/homebrew/bin/brew ]; then
  eval "$(/opt/homebrew/bin/brew shellenv bash 2>/dev/null)"
fi
# python3 on PATH must be >= 3.11 (the system /usr/bin/python3 is 3.9): a shim directory with python3 -> WUJI_PYTHON.
WUJI_PYTHON=${WUJI_PYTHON:-/opt/homebrew/bin/python3.12}
if [ -x "$WUJI_PYTHON" ]; then
  mkdir -p "$WUJI_STATE_DIR/bin"
  ln -sf "$WUJI_PYTHON" "$WUJI_STATE_DIR/bin/python3"
  export PATH="$WUJI_STATE_DIR/bin:$PATH"
fi
export HOMEBREW_NO_AUTO_UPDATE=1
export DEVELOPER_DIR=${DEVELOPER_DIR:-/Applications/Xcode.app/Contents/Developer}
export JOBS=${JOBS:-$(sysctl -n hw.ncpu)}
# build-wuji-fileset-ref.py: reuse the cached RELEASE fileset reference.
export WUJI_FAST_REF=${WUJI_FAST_REF:-1}
# The OS profile board.toml selects, its local IPSW (instead of HTTP range reads of the CDN URL) and trust cache names:
# no script below names an iOS build itself.
eval "$(python3 "$_wuji_env_dir/os_env.py")"
unset _wuji_env_dir
# The QcaBluetooth checkout the kernel's Bluetooth archive compiles (build-wuji-legacy-display-27.py), when not passed explicitly.
if [ -z "${QCA_BLUETOOTH_DIR:-}" ] && [ -f "$WUJI_HOME/refs/QcaBluetooth/include/qbt.h" ]; then
  export QCA_BLUETOOTH_DIR="$WUJI_HOME/refs/QcaBluetooth"
fi
