#!/usr/bin/env python3
"""Rebuild ArmCpu with wuji's patches (patches/ArmCpu/*.patch), right after component:ArmCpu built the catalog source.

build-arm-driver.py compiles drivers/ArmCpu/ArmCpu.cpp of the resolved tree, a link to UniXNU's checkout that the tree resolution
keeps, and records the command in build/armcpu/compile-command.json. Listed after component:ArmCpu in board.toml, this step
compiles a patched copy with that same command and replaces build/armcpu/libArmCpu.a, so UniXNU's checkout stays untouched.
"""
import json
import shutil
import subprocess
import sys
from pathlib import Path


def main():
    tree = Path.cwd().resolve()
    out = tree / 'build/armcpu'
    source_dir = (tree / 'drivers/ArmCpu').resolve()
    patches = sorted(((tree / 'kits/wuji').resolve().parent / 'patches/ArmCpu').glob('*.patch'))
    if not patches:
        sys.exit('patches/ArmCpu has no patch')
    command = json.loads((out / 'compile-command.json').read_text())
    original = str(tree / 'drivers/ArmCpu/ArmCpu.cpp')
    if original not in command:
        sys.exit('build/armcpu/compile-command.json does not compile drivers/ArmCpu/ArmCpu.cpp')
    work = tree / 'build/wuji-armcpu'
    if work.exists():
        shutil.rmtree(work)
    shutil.copytree(source_dir, work / 'src', ignore=shutil.ignore_patterns('.git'))
    for patch in patches:
        subprocess.run(['patch', '-p1', '--forward', '--quiet', '-i', str(patch)], cwd=work / 'src', check=True)
    obj = out / 'ArmCpu.o'
    command = [str(work / 'src/ArmCpu.cpp') if a == original else a for a in command]
    record = json.loads((tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json')
                        .read_text().strip().rstrip(','))
    result = subprocess.run(command, cwd=record['directory'], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    (work / 'compile.log').write_text(result.stdout)
    if result.returncode:
        sys.exit(result.stdout[-3500:])
    archive = out / 'libArmCpu.a'
    archive.unlink(missing_ok=True)
    subprocess.run(['xcrun', 'ar', 'rcs', str(archive), str(obj)], check=True)
    print(f'wuji-armcpu: {source_dir} + {", ".join(p.name for p in patches)} -> {archive}')


if __name__ == '__main__':
    main()
