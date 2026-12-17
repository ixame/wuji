#!/usr/bin/env python3
"""Compile UniXNU-sheng's HID input device and wuji's buttons for the iPadOS 27 legacy display archive.

UniXNU-sheng's build-gop-legacy-display-27.py binds NativeHidInput.o (with the command it was compiled with) and links
ButtonProbe.o, both from scripts/build-sheng-source-drivers.py, which also compiles sheng's storage and Novatek touch. wuji has
neither of those, so this script compiles only the two input sources, with that builder's own compile command
(compile_command) and headers: the OS profile's pinned public IOHIDFamily (refer/IOHIDFamily) as IOKit/hid and IOKit/hidsystem,
and the macOS SDK's Kernel.framework after xnu's own. ShengHidInput is the catalog's (components.toml) at its pinned revision,
cloned once into build/. Outputs in build/wuji-hid-input: NativeHidInput.o and NativeHidInput.command.json (the keyboard
cover of sheng reuses that command; wuji has none), ButtonProbe.o, report.json.
"""
import hashlib
import importlib.util
import json
import os
import re
import shutil
import subprocess
import sys
import tomllib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/wuji-hid-input'


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def catalog_source(component, probe):
    """The catalog's component at its pinned revision (components.toml), cloned once into build/wuji-hid-src/."""
    text = (ROOT / 'components.toml').read_text()
    block = next(b for b in text.split('[[component]]') if re.search(rf'^id = "{component}"$', b, re.M))
    entry = {key: re.search(rf'^{key} = "([^"]+)"$', block, re.M).group(1) for key in ('repository', 'revision')}
    clone = ROOT / 'build/wuji-hid-src' / component
    head = subprocess.run(['git', '-C', str(clone), 'rev-parse', 'HEAD'], capture_output=True, text=True).stdout.strip()
    if not (clone / probe).is_file() or head != entry['revision']:
        if clone.exists():
            shutil.rmtree(clone)
        clone.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run(['git', 'clone', '--quiet', entry['repository'], str(clone)], check=True)
        subprocess.run(['git', '-C', str(clone), 'checkout', '--quiet', entry['revision']], check=True)
    return clone, entry['revision']


def main():
    drivers = load('sheng_source_drivers', ROOT / 'scripts/build-sheng-source-drivers.py')
    headers = load('storage_headers', ROOT / 'scripts/prepare-storage-headers.py')
    target = load('kernel_target', ROOT / 'scripts/kernel_target.py')
    profile = tomllib.loads(Path(os.environ['UNIXNU_OS_PROFILE']).read_text())
    pins = {entry['name']: entry for entry in profile.get('source', [])}
    hid = ROOT / 'refer/IOHIDFamily'
    headers.pinned_source(hid, pins['IOHIDFamily']['commit'])
    shengHid, revision = catalog_source('ShengHidInput', 'NativeHidInput.cpp')
    OUT.mkdir(parents=True, exist_ok=True)
    include = OUT / 'headers/include'
    if include.exists():
        shutil.rmtree(include)
    for source_dir, relative in ((hid / 'IOHIDFamily', 'IOKit/hid'), (hid / 'IOHIDSystem/IOKit/hidsystem', 'IOKit/hidsystem')):
        destination = include / relative
        destination.mkdir(parents=True, exist_ok=True)
        for path in sorted(source_dir.glob('*.h')):
            shutil.copyfile(path, destination / path.name)
    sdk = Path(subprocess.check_output(['xcrun', '--sdk', 'macosx', '--show-sdk-path'], text=True).strip())
    includes = ['-I', str(include), '-idirafter', str(sdk / 'System/Library/Frameworks/Kernel.framework/Versions/A/Headers')]
    extra = ['-I', str(ROOT / '.cache/xnu-work/osfmk')]
    recipe = ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
    record = json.loads(recipe.read_text().strip().rstrip(','))
    package = (ROOT / 'kits/wuji').resolve()
    report = dict(ShengHidInput=dict(path=str(shengHid), revision=revision), IOHIDFamily=pins['IOHIDFamily']['commit'], objects={})
    for source, flags in ((package / 'HidDevices/NativeHidInput.cpp', ['-DNATIVE_HID_SOURCE_API=1', f'-DWUJI_SHENG_HID_INPUT="{shengHid / "NativeHidInput.cpp"}"']), (package / 'ButtonProbe.cpp', []), (package / 'TouchProbe.cpp', [])):
        output = OUT / (source.stem + '.o')
        output.unlink(missing_ok=True)
        command = drivers.compile_command(record, source, output, includes, extra + flags)
        (OUT / (source.stem + '.command.json')).write_text(json.dumps(command, indent=2) + '\n')
        result = subprocess.run(command, cwd=record['directory'], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (OUT / (source.stem + '.log')).write_text(result.stdout)
        if result.returncode:
            sys.exit(f'{source.name}: compile failed\n{result.stdout[-5000:]}')
        target.check_object(output.read_bytes(), source.name)
        report['objects'][source.name] = dict(source=str(source), source_sha256=sha(source), object_sha256=sha(output))
        print(f'PASS: {source.name}: {target.TRIPLE} relocatable object')
    (OUT / 'report.json').write_text(json.dumps(report, indent=2) + '\n')


if __name__ == '__main__':
    main()
