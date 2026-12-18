#!/usr/bin/env python3
"""Print shell assignments for the OS profile board.toml selects, so no build script names an iOS build itself.

  eval "$(python3 scripts/build/os_env.py)"   (env.sh does this)

WUJI_PROFILE      board.toml [board] os_profile, e.g. ipados-27.3-24C69
WUJI_OS_BUILD     the profile's [ipsw] build, e.g. 24C69
WUJI_OS_VERSION   the profile's [ipsw] version
UNIXNU_IPSW       only when unset: the first <...>_<version>_<build>_Restore.ipsw under ~/Downloads (recursively)
WUJI_TC_STATIC    out/ipsw/<build>/<StaticTrustCache file> (relative to the device directory, as package27.sh uses it)
WUJI_TC_SYSTEM    out/ipsw/<build>/<Cryptex1,SystemTrustCache file>
"""
import os
import plistlib
import shlex
import sys
import tomllib
import zipfile
from pathlib import Path

repo = Path(__file__).resolve().parents[2]
board = tomllib.loads((repo / 'board.toml').read_text())
profile = board['board']['os_profile']
unixnu = (repo / board.get('package', {}).get('unixnu', '../UniXNU')).resolve()
ipsw = tomllib.loads((unixnu / 'profiles/os' / profile / 'profile.toml').read_text())['ipsw']
out = {'WUJI_PROFILE': profile, 'WUJI_OS_BUILD': ipsw['build'], 'WUJI_OS_VERSION': ipsw['version']}

path = os.environ.get('UNIXNU_IPSW')
if not path:
    name = f"_{ipsw['version']}_{ipsw['build']}_Restore.ipsw"
    found = sorted(p for p in (Path.home() / 'Downloads').rglob('*' + name) if p.is_file())
    path = str(found[0]) if found else ''
    if path:
        out['UNIXNU_IPSW'] = path
if path and not path.startswith(('http://', 'https://')):
    with zipfile.ZipFile(path) as z:
        manifest = plistlib.loads(z.read('BuildManifest.plist'))
    for identity in manifest['BuildIdentities']:
        if identity['Info'].get('DeviceClass') == ipsw['device_class'] and identity['Info'].get('RestoreBehavior') == 'Erase':
            m = identity['Manifest']
            base = f"../UniXNU/out/ipsw/{ipsw['build']}/"
            out['WUJI_TC_STATIC'] = base + Path(m['StaticTrustCache']['Info']['Path']).name
            out['WUJI_TC_SYSTEM'] = base + Path(m['Cryptex1,SystemTrustCache']['Info']['Path']).name
            break
    else:
        sys.exit(f'os_env.py: no Erase identity for {ipsw["device_class"]} in {path}')
for key, value in out.items():
    print(f'export {key}={shlex.quote(value)}')
