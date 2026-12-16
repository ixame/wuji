#!/usr/bin/env python3
"""Apply wuji's Ath12kWifi patches (WCN7860 "Peach v2" support + generic ath12k fixes) to a prepared module.

Usage: apply.py <Ath12kWifi module dir>

Run it right after the module's tools/prepare.sh and before compiling (in a copy of UniXNU-sheng's
scripts/build-ath12k-wifi.py: after the `tools/prepare.sh` subprocess call, before the compile jobs):

    subprocess.run(['python3', str(WUJI / 'patches/Ath12kWifi/apply.py'), str(module)], check=True)

prepare.sh lays out out/ath12k-src as symlinks into deps/linux plus generated copies, then applies the
component's own patches. Like tools/apply-ath12k-patches.py, each target that is still a symlink is
replaced by a regular copy first, so deps/ is never written. Patches go in with `git apply` (exact
context, no fuzz); one that is already applied (the tree was not re-prepared) is skipped, one that
applies neither way stops the build. The result is recorded in out/wuji-ath12k-patches.json.

Build-time A/B knobs (add -D... to the ath12k compile flags; defaults in brackets):
  NW_WCN7860_MAX_RADIOS [1]            wifi7/hw.c (0001)
  NW_WCN7860_INTERNAL_SLEEP_CLOCK [1]  wifi7/hw.c (0001)
  NW_WCN7860_MLO_TLV [0]               qmi.c (0003)
  NW_WCN7860_ON_DEMAND_MEM [2]         qmi.c (0003): 0 never, 1 always, 2 as PHY capability TLV 0x17 says
"""
import hashlib
import json
import os
import re
import subprocess
import sys
from pathlib import Path

here = Path(__file__).resolve().parent
module = Path(sys.argv[1]).resolve()
tree = module / 'out/ath12k-src'
if not (tree / 'wifi7/hw.c').is_file():
    sys.exit(f'{tree}: not a prepared Ath12kWifi tree (run tools/prepare.sh first)')

def sha(data):
    return hashlib.sha256(data).hexdigest()

# git apply as a strict patch(1): exact context (offsets allowed, no fuzz), and unlike Apple's patch a reversed
# check never silently turns into a forward one. The ceiling keeps git from treating an enclosing repository
# (the component checkout) as the patch root.
git = ['git', 'apply', '-p1']
env = dict(os.environ, GIT_CEILING_DIRECTORIES=str(tree.parent))
records = []
for name in (here / 'series').read_text().splitlines():
    name = name.strip()
    if not name or name.startswith('#'):
        continue
    patch = here / name
    text = patch.read_text()
    targets = re.findall(r'^\+\+\+ b/(\S+)', text, re.M)
    if not targets:
        sys.exit(f'{name}: no targets')
    inputs = {}
    for target in targets:
        destination = tree / target
        data = destination.read_bytes()
        inputs[target] = data
        if destination.is_symlink():
            destination.unlink()
            destination.write_bytes(data)
    forward = subprocess.run([*git, '--check', str(patch)], cwd=tree, env=env, capture_output=True, text=True)
    if forward.returncode == 0:
        subprocess.run([*git, str(patch)], cwd=tree, env=env, check=True)
        state = 'applied'
    elif subprocess.run([*git, '--check', '-R', str(patch)], cwd=tree, env=env, capture_output=True).returncode == 0:
        state = 'already applied'
    else:
        sys.stderr.write(forward.stderr)
        sys.exit(f'{name}: does not apply to {tree}')
    for target in targets:
        records.append({'patch': name, 'target': target, 'state': state,
                        'patch_sha256': sha(patch.read_bytes()),
                        'input_sha256': sha(inputs[target]),
                        'output_sha256': sha((tree / target).read_bytes())})
    print(f'{name}: {state} ({", ".join(dict.fromkeys(targets))})')
(module / 'out/wuji-ath12k-patches.json').write_text(json.dumps(records, indent=2) + '\n')
