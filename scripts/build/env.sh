# shellcheck shell=bash
# Host environment for the wuji local build/test scripts (sourced by package27.sh, fast-payload.sh, build-and-cycle.sh).
# Every path has a default under ~/code/unixnu and can be overridden from the environment.
#
#   WUJI_HOME        the work root holding UniXNU/, uefi-wuji/, refs/, captures/, images/, secrets/, seed/ (default ~/code/unixnu)
#   WUJI_STATE_DIR   build state outside git: the trust-cache bundle, the build lock, boots/ (default $WUJI_HOME/build-state)
#   WUJI_BOOTS_DIR   where package27.sh copies boots/<worktree>.img (default $WUJI_STATE_DIR/boots)
#   WUJI_BUILD_LOCK  the one build lock (every build writes ../UniXNU/out/wuji; default $WUJI_STATE_DIR/wuji-build.lock)
#   WUJI_PYTHON      the python3 the UniXNU tools run with (needs >= 3.11 for tomllib; default /opt/homebrew/bin/python3.12)
#   UNIXNU_IPSW      local 24A446 IPSW (scripts/unixnu/ipsw.py --ipsw); default ~/Downloads/<the iPad17,x 27.0.1 IPSW> if present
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
# Local IPSW instead of HTTP range reads of the CDN URL in board.toml (scripts/unixnu/ipsw.py: --ipsw or UNIXNU_IPSW).
if [ -z "${UNIXNU_IPSW:-}" ]; then
  _wuji_ipsw="$HOME/Downloads/iPad17,1,iPad17,2,iPad17,3,iPad17,4_27.0.1_24A446_Restore.ipsw"
  [ -f "$_wuji_ipsw" ] && export UNIXNU_IPSW="$_wuji_ipsw"
  unset _wuji_ipsw
fi
unset _wuji_env_dir
