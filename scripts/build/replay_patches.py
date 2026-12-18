"""Replay a device's XNU patch series the way UniXNU's patches.py does (strict git apply).

usage: replay_patches.py DEVICE UNIXNU SOC XNU_SRC [OS_PROFILE] [ARCH]
"""
import subprocess
import sys
import tempfile
from pathlib import Path

import tomllib

device, unixnu, soc, xnu = (Path(a).resolve() for a in sys.argv[1:5])
os_profile = sys.argv[5] if len(sys.argv) > 5 else tomllib.loads((device / 'board.toml').read_text())['board']['os_profile']
arch = sys.argv[6] if len(sys.argv) > 6 else 'arm64e'
roots = {
    'arch': unixnu / 'profiles/arch' / arch,
    'os': unixnu / 'profiles/os' / os_profile,
    'soc': soc,
    'device': device,
}
board = tomllib.loads((device / 'board.toml').read_text())
series_refs = board['kernel']['patch_series']


def resolve(ref):
    prefix, sep, rest = ref.partition(':')
    if sep and prefix in roots:
        return roots[prefix] / rest
    if sep and prefix == 'component':
        raise SystemExit(f'component patch not handled: {ref}')
    return None


selected = []
for ref in series_refs:
    series = resolve(ref)
    for number, line in enumerate(series.read_text().splitlines(), 1):
        entry = line.strip()
        if not entry or entry.startswith('#'):
            continue
        path = resolve(entry) or series.parent / entry
        selected.append((ref, path.resolve()))

with tempfile.TemporaryDirectory() as tmp:
    work = Path(tmp) / 'xnu'
    subprocess.run(['git', 'clone', '-q', '--shared', '--no-checkout', str(xnu), str(work)], check=True)
    subprocess.run(['git', '-C', str(work), 'checkout', '-q', '--detach', 'HEAD'], check=True)
    for ref, path in selected:
        result = subprocess.run(['git', '-C', str(work), 'apply', str(path)], capture_output=True, text=True)
        label = f'{ref} -> {path.name}'
        if result.returncode:
            print(f'FAIL  {label}\n{result.stderr.strip()}')
            sys.exit(1)
        print(f'ok    {label}')
print(f'all {len(selected)} patches applied')
