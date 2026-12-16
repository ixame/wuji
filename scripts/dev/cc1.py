#!/usr/bin/env python3
"""Compile one package file with the exact compile_c/compile_cpp flags of scripts/build-wuji-legacy-display-27.py.
usage: scripts/dev/cc1.py c|cpp SRC OUT [recipe] [extra...]
Needs one finished package27.sh build (the compile recipes under UniXNU/out/wuji/.../tree). Fast check of a package/*.c(pp) edit
before a full build; WUJI_HOME as in scripts/build/env.sh."""
import json, os, subprocess, sys
from pathlib import Path
HOME = Path(os.environ.get('WUJI_HOME') or Path.home() / 'code/unixnu')
ROOT = HOME / 'UniXNU/out/wuji/ipados-27.0.1-24A446/wuji_ipados27/tree'
PKG = str(Path(__file__).resolve().parents[2] / 'package')
kind, src, dst = sys.argv[1], sys.argv[2], sys.argv[3]
rest = sys.argv[4:]
if kind == 'cpp':
    r = json.loads((ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json').read_text().strip().rstrip(','))
    cmd, args, i = [], r['arguments'], 0
    while i < len(args):
        v = args[i]
        if v == r['file']: cmd.append(src)
        elif v == '-o': cmd += ['-o', dst]; i += 1
        elif v in ('-MF', '-MT', '-MJ'): i += 1
        elif v == '-Xclang' and args[i + 1].startswith('-W'): i += 1
        elif not v.startswith('-W'): cmd.append(v)
        i += 1
    cmd += ['-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-unnecessary-virtual-specifier', '-Wno-c99-designator',
            '-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion', '-I', str(ROOT / '.cache/xnu-work/osfmk'), *rest]
    d = r['directory']
else:
    recipe = rest[0] if rest and rest[0].endswith('.json') else 'osfmk/DEVELOPMENT/startup.o.json'
    if rest and rest[0].endswith('.json'): rest = rest[1:]
    rc = json.loads((ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837' / recipe).read_text().strip().rstrip(','))
    cmd, args, i = [], rc['arguments'], 0
    while i < len(args):
        v = args[i]
        if v == rc['file']: cmd.append(src)
        elif v in ('-o', '-MF', '-MT', '-MJ'):
            if v == '-o': cmd += ['-o', dst]
            i += 1
        elif v == '-Xclang' and args[i + 1].startswith('-W'): i += 1
        elif not v.startswith('-W'): cmd.append(v)
        i += 1
    cmd += ['-Wall', '-Wextra', '-Werror', '-mgeneral-regs-only', '-I', str(ROOT / '.cache/xnu-work/osfmk'), '-I', str(ROOT / 'kits/wuji'), *rest]
    d = rc['directory']
import os
env = dict(os.environ); env["SDKROOT"] = subprocess.check_output(["xcrun", "--sdk", "iphoneos", "--show-sdk-path"], text=True).strip()
p = subprocess.run(cmd, cwd=d, env=env)
sys.exit(p.returncode)
