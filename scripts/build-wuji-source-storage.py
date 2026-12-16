#!/usr/bin/env python3
"""Build UniXNU's source storage archive for wuji (UniXNU-sheng's iPadOS 27 storage path).

The official builder, scripts/build-sheng-source-storage.py, compiles ShengUfs, RamBlock, VerifiedRoot and the storage
and log sources of a device package into build/sheng-source-storage/libShengSourceStorage.a. wuji differs only below
ShengUfs: the root image, its vroot tables and the log are pinned files of Android's userdata joined into a virtual
userdata disk (bsd/dev/wuji_ufs.c, scripts/wuji-vud.py), moved by the kernel's wuji UFS transport. So this script
stages a device directory with

    package/                 wuji's package (kits/wuji), which carries UniXNU-sheng's storage and log sources
    drivers/ShengUfs/        the catalog's ShengUfs with patches/ShengUfs/wuji-transport.patch applied

and runs the official builder on it with the given arguments (--policy-dir ...).
"""
import shutil
import subprocess
import sys
from pathlib import Path


def shengufs_source(tree):
    """The catalog's ShengUfs at its pinned revision (components.toml), cloned once into build/."""
    import re
    text = (tree / 'components.toml').read_text()
    block = next(b for b in text.split('[[component]]') if re.search(r'^id = "ShengUfs"$', b, re.M))
    entry = {key: re.search(rf'^{key} = "([^"]+)"$', block, re.M).group(1) for key in ('repository', 'revision')}
    for candidate in (tree / 'drivers/ShengUfs',):
        if (candidate / 'NativeUfs.cpp').is_file():
            return candidate
    clone = tree / 'build/wuji-storage-src/ShengUfs'
    if not (clone / 'NativeUfs.cpp').is_file() or subprocess.run(
            ['git', '-C', str(clone), 'rev-parse', 'HEAD'], capture_output=True, text=True).stdout.strip() != entry['revision']:
        if clone.exists():
            shutil.rmtree(clone)
        clone.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run(['git', 'clone', '--quiet', entry['repository'], str(clone)], check=True)
        subprocess.run(['git', '-C', str(clone), 'checkout', '--quiet', entry['revision']], check=True)
    return clone


def main():
    tree = Path.cwd().resolve()
    device = tree / 'kits/wuji'
    package = device if (device / 'SourceStorage.cpp').is_file() else None
    if package is None:
        sys.exit('kits/wuji has no SourceStorage.cpp')
    source = shengufs_source(tree)
    patch = None
    for candidate in (tree / 'patches/ShengUfs/wuji-transport.patch', device.parent.parent / 'patches/ShengUfs/wuji-transport.patch'):
        if candidate.is_file():
            patch = candidate
            break
    if patch is None:
        # kits/wuji links the device repository's package/; its patches/ sit beside it.
        linked = (tree / 'kits/wuji').resolve().parent / 'patches/ShengUfs/wuji-transport.patch'
        patch = linked if linked.is_file() else None
    if patch is None:
        sys.exit('patches/ShengUfs/wuji-transport.patch not found')
    stage = tree / 'build/wuji-storage-device'
    if stage.exists():
        shutil.rmtree(stage)
    (stage / 'drivers').mkdir(parents=True)
    (stage / 'package').symlink_to(package.resolve())
    ufs = stage / 'drivers/ShengUfs'
    shutil.copytree(source.resolve(), ufs, ignore=shutil.ignore_patterns('.git', 'tests'))
    subprocess.run(['patch', '-p1', '--forward', '--quiet', '-i', str(patch)], cwd=ufs, check=True)
    if b'#define WUJI_TRANSPORT 1' not in (ufs / 'NativeUfs.cpp').read_bytes():
        sys.exit('the wuji transport patch did not apply')
    # Further wuji patches beside the transport patch, in name order (wuji-apple-fabric.patch: the interconnect).
    extra = sorted(p for p in patch.parent.glob('*.patch') if p.name != patch.name)
    for more in extra:
        subprocess.run(['patch', '-p1', '--forward', '--quiet', '-i', str(more)], cwd=ufs, check=True)
    print(f'wuji-source-storage: ShengUfs {source.resolve()} + {", ".join(p.name for p in [patch, *extra])}')
    official = tree / 'scripts/build-sheng-source-storage.py'
    subprocess.run([sys.executable, str(official), '--tree', str(tree), '--device', str(stage), *sys.argv[1:]], check=True)
    # package/WujiSourceDefaults.c: weak zero definitions for the sheng-only components the sources read. Compiled with
    # the official builder's own command for BootLogDefaults.c and added to its archive.
    import json
    out = tree / 'build/sheng-source-storage'
    command = json.loads((out / 'BootLogDefaults.command.json').read_text())
    source, obj = package / 'WujiSourceDefaults.c', out / 'WujiSourceDefaults.o'
    command = [str(source) if a.endswith('BootLogDefaults.c') else str(obj) if a.endswith('BootLogDefaults.o') else
               str(obj.with_suffix('.d')) if a.endswith('BootLogDefaults.d') else a for a in command]
    record = json.loads((tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/osfmk/DEVELOPMENT/startup.o.json')
                        .read_text().strip().rstrip(','))
    subprocess.run(command, cwd=record['directory'], check=True)
    subprocess.run(['xcrun', 'ar', 'rs', str(out / 'libShengSourceStorage.a'), str(obj)], check=True)
    shutil.copyfile(out / 'libShengSourceStorage.a', tree / 'build/sheng-ufs/libShengUfs.a')
    print(f'wuji-source-storage: added {obj.name}')


if __name__ == '__main__':
    main()
