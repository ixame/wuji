#!/usr/bin/env python3
"""Add the device-side wujistored login/download server and its launchd job to a wuji addon.

usage: stage-wujistore-runtime.py ADDON_DIR TOOLS_DIR OUT_DIR

ADDON_DIR is an already-built wuji addon directory (gpuaddon.bin + owner-trust.bundle), e.g. addons/addon17m.
TOOLS_DIR holds the signed iOS binaries ipatool, unfairplay and wujistored. OUT_DIR gets the new gpuaddon.bin
and owner-trust.bundle. The private enrollment snapshot is already compiled into wujistored and never enters
the addon.
"""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import plistlib
import shutil
import sys

root = Path(__file__).resolve().parents[1]
unixnu = root.parent / 'UniXNU'


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


runtime = load('build_boot_runtime', unixnu / 'scripts/build-boot-runtime.py')
writer = load('addon_add_dir', unixnu / 'scripts/addon-add-dir.py')
audio = load('stage_audio_runtime', root / 'scripts/stage-audio-runtime.py')

JOB_LABEL = 'org.unixnu.wujistore'
JOB_PLIST = JOB_LABEL + '.plist'
EXEC = '/usr/libexec/wujistored'


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('addon', type=Path, help='input directory with gpuaddon.bin and owner-trust.bundle')
    parser.add_argument('tools', type=Path, help='directory with signed ipatool, unfairplay and wujistored')
    parser.add_argument('output', type=Path)
    parser.add_argument('--work', type=Path)
    args = parser.parse_args()
    addon = args.addon.resolve()
    tools = args.tools.resolve()
    out = args.output.resolve()
    work = (args.work or out.parent / 'wujistore-stage').resolve()
    shutil.rmtree(work, ignore_errors=True)
    (work / 'appstore').mkdir(parents=True)
    (work / 'appsync-libexec').mkdir()
    (work / 'daemons').mkdir()
    (work / 'xpc').mkdir()
    (work / 'signed-addon').mkdir()

    for name in ('ipatool', 'unfairplay'):
        src = tools / name
        if not src.is_file():
            raise SystemExit(f'missing signed tool: {src}')
        shutil.copy2(src, work / 'appstore' / name)
    # xpcproxy's system policy denies process-exec under /private/var. The
    # AppSync runtime's /usr/libexec overlay is an allowed execution path.
    for name in ('wujistored', 'wuji-appopen'):
        src = tools / name
        if not src.is_file():
            raise SystemExit(f'missing signed tool: {src}')
        shutil.copy2(src, work / 'appsync-libexec' / name)

    job = dict(
        Label=JOB_LABEL,
        ProgramArguments=[EXEC],
        RunAtLoad=True,
        KeepAlive=True,
        ThrottleInterval=10,
    )
    (work / 'daemons' / JOB_PLIST).write_bytes(plistlib.dumps(job, fmt=plistlib.FMT_BINARY, sort_keys=False))

    entries = {name: body for name, _, body in writer.read(addon / 'gpuaddon.bin')}
    if 'xpc/launchd.plist' not in entries or 'xpc/launchd.plist.sig' not in entries:
        raise SystemExit('input addon has no merged launchd cache')
    cache = plistlib.loads(entries['xpc/launchd.plist'])
    key = '/System/Library/LaunchDaemons/' + JOB_PLIST
    if key in cache['LaunchDaemons']:
        raise SystemExit(f'launchd cache already has {key}')
    cache['LaunchDaemons'][key] = job
    cache_path = work / 'xpc/launchd.plist'
    cache_path.write_bytes(plistlib.dumps(cache, fmt=plistlib.FMT_BINARY, sort_keys=False))
    signed = runtime.sign_launchd_cache(cache_path)
    print(f'launchd cache {signed["cdhash"]} (existing jobs kept, added {JOB_LABEL})')

    candidate = work / 'new-addon.bin'
    runtime.script('addon-add-dir.py', addon / 'gpuaddon.bin', candidate,
                   'appstore', work / 'appstore', 'appsync/libexec', work / 'appsync-libexec',
                   'daemons', work / 'daemons', 'xpc', work / 'xpc')
    if os.path.getsize(candidate) > 64 * 1024 * 1024:
        raise SystemExit(f'addon exceeds the 64 MiB cap: {os.path.getsize(candidate)} bytes')
    system_executables = {}
    service_report = addon / 'appsync-service.json'
    if service_report.is_file():
        system_executables = json.loads(service_report.read_text()).get('system_executables') or {}
    hashes = runtime.addon_hashes(candidate, work / 'signed-addon', audio.AUDIO_SYSTEM_PLUGINS,
                                  system_executables)
    modules_before, known = audio.trust_hashes(addon / 'owner-trust.bundle')
    missing = sorted(set(hashes) - known)
    trust = work / 'owner-trust.bundle'
    if missing:
        runtime.script('trust-append-module.py', addon / 'owner-trust.bundle', trust, *missing)
    else:
        shutil.copy2(addon / 'owner-trust.bundle', trust)
    modules_after, known_after = audio.trust_hashes(trust)
    if not set(hashes) <= known_after or not known <= known_after:
        raise SystemExit('owner trust is missing an addon CDHash')
    if modules_after != modules_before + bool(missing):
        raise SystemExit('owner trust module count changed unexpectedly')

    out.mkdir(parents=True, exist_ok=True)
    shutil.copy2(candidate, out / 'gpuaddon.bin')
    shutil.copy2(trust, out / 'owner-trust.bundle')
    (out / 'wujistore-addon.json').write_text(json.dumps(dict(
        label=JOB_LABEL, executable=EXEC, addon_bytes=os.path.getsize(candidate),
        original_scanned_hashes=len(known), appended_hashes=len(missing),
        cache_cdhash=signed['cdhash'], trust_modules_before=modules_before,
        trust_modules_after=modules_after), indent=2) + '\n')
    print(f'{out}: addon {os.path.getsize(candidate)} bytes, appended {len(missing)} trust hashes, '
          f'{modules_before} -> {modules_after} modules')


if __name__ == '__main__':
    main()
