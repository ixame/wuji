#!/usr/bin/env python3
"""Add UniXNU's AppSync runtime (owner-signed installd, backboardd, MobileInstallationHelperService and SpringBoard loading
UniXNUAppSync.dylib, the ldid signer library, unixnu-appinst, trust) to a hand-built Data addon.

usage: stage-appsync-runtime.py IN OUT --os-image SYSTEM.dmg [--work DIR]
IN and OUT are directories holding gpuaddon.bin and owner-trust.bundle (package27.sh WUJI_GPU_ADDON). OUT gets both, the other
*.json reports of IN, appsync-service.json (the tool's report) and appsync-runtime.json; the build products stay in --work (default
OUT/work). Nothing here belongs in git: the four executables are Apple's, read from the OS image at staging time and changed there.

This is UniXNU scripts/build-boot-runtime.py's payload.runtime AppSync path (lines 465-481, trust append 560-583; sheng sets
payload.runtime.appsync = true), run by hand like scripts/stage-bluetooth-runtime.py because wuji builds its GPU addon and owner
trust outside payload.runtime. os_mount and addon_hashes are imported unchanged, and the official addon-add-dir.py and
trust-append-module.py do the writing:
  1. UniXNU scripts/appsync/build.py --os-root <mounted OS> --output WORK/appsync (verbatim: it refuses any executable whose SHA-256
     differs from its per-build pins (PINS_BY_BUILD), adds /usr/lib/UniXNUAppSync.dylib to each, re-signs ad hoc with the original identifier and
     entitlements, builds the signer library from the pinned ldid/OpenSSL/libplist sources (signer.py, cached in UniXNU/.cache))
  2. addon-add-dir.py: the report's four directories (appsync/lib, appsync/libexec, appsync/helper, appsync/coreservices)
  3. addon_hashes with the report's system_executables (nested Apple code copied unchanged inside the SpringBoard and helper
     bundles keeps Apple's signature) and append the CDHashes the trust bundle lacks
Before anything is written to OUT the checks of stage-audio-runtime.py run (NGPUADD2 header and the 64 MiB cap, every trust
module as DarwinBoot parses it, no private Wi-Fi input), plus: entries outside appsync/ unchanged, the addon's appsync/ entries
equal the built files. No launchd change (the copies keep the system paths, so the stock jobs start them). Run it after
stage-bluetooth-runtime.py and stage-launchd-environment.py. At boot, patch 0075 (wuji-f 0x20000000) mounts
/private/var/ngpu/appsync/lib over /usr/lib and, only when that union is up, libexec over /usr/libexec, helper over the
MobileInstallationHelperService .xpc and coreservices over /System/Library/CoreServices; 0076 trusts user apps."""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import shutil
import sys

PREFIXES = ['appsync/coreservices/', 'appsync/helper/', 'appsync/lib/', 'appsync/libexec/']
# build.py's outputs, each owner-signed and checked against its CDHash after the addon round trip.
OWNER_FILES = {
    'lib/UniXNUAppSync.dylib', 'lib/libunixnu-ldid.dylib', 'libexec/unixnu-appinst', 'libexec/installd', 'libexec/backboardd',
    'helper/com.apple.MobileInstallationHelperService', 'coreservices/SpringBoard.app/SpringBoard',
}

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


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('input', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('--os-image', type=Path, required=True, help='the OS system volume image (read-only; reused if attached)')
    parser.add_argument('--work', type=Path)
    args = parser.parse_args()
    source, out = args.input.resolve(), args.output.resolve()
    if source == out:
        raise SystemExit('OUT must differ from IN')
    work = (args.work or out / 'work').resolve()
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    out.mkdir(parents=True, exist_ok=True)
    before = audio.addon_names(source / 'gpuaddon.bin')
    if any(name.startswith('appsync/') for name in before):
        raise SystemExit('IN already holds an AppSync runtime')
    before_bodies = {name: body for name, _, body in writer.read(source / 'gpuaddon.bin')}
    modules_before, known = audio.trust_hashes(source / 'owner-trust.bundle')

    # build-boot-runtime.py 466-481
    appsync = work / 'appsync'
    mount_work = work / 'appsync-os'
    mount_work.mkdir()
    with runtime.os_mount(args.os_image, mount_work) as mount:
        runtime.script('appsync/build.py', '--os-root', mount, '--output', appsync)
    report = json.loads((appsync / 'report.json').read_text())
    expected = os.environ.get('UNIXNU_IPSW_BUILD') or os.environ.get('WUJI_OS_BUILD') or report.get('build')
    if (report.get('target'), report.get('build'), report.get('scope')) != ('ios27', expected, 'all-user-bundles'):
        raise SystemExit('unexpected AppSync report: ' + str((report.get('target'), report.get('build'), report.get('scope'))))
    if set(report['files']) != OWNER_FILES:
        raise SystemExit('unexpected AppSync outputs: ' + ', '.join(sorted(set(report['files']) ^ OWNER_FILES)))
    directories, prefixes = [], []
    for prefix, relative in report['directories'].items():
        if (not prefix or Path(prefix).is_absolute() or '..' in Path(prefix).parts or
                Path(relative).is_absolute() or '..' in Path(relative).parts):
            raise SystemExit('invalid AppSync runtime directory')
        directories += [prefix, appsync / relative]
        prefixes.append(prefix.rstrip('/') + '/')
    if sorted(prefixes) != PREFIXES:
        raise SystemExit('unexpected AppSync runtime prefixes: ' + ', '.join(prefixes))

    addon = work / 'appsync-addon.bin'
    runtime.script('addon-add-dir.py', source / 'gpuaddon.bin', addon, *directories)
    after = audio.addon_names(addon)
    bodies = {name: body for name, _, body in writer.read(addon)}
    ours = lambda name: name.startswith(tuple(prefixes))
    if sorted(n for n in before if not ours(n)) != sorted(n for n in after if not ours(n)) or \
            any(bodies[n] != before_bodies[n] for n in after if not ours(n)):
        raise SystemExit('addon-add-dir changed entries outside the AppSync prefixes')
    expected = {p.rstrip('/') + '/' + f.relative_to(appsync / r).as_posix()
                for p, r in report['directories'].items() for f in (appsync / r).rglob('*') if f.is_file()}
    staged = {n for n in after if ours(n)}
    if staged != expected:
        raise SystemExit(f'addon AppSync entries differ from the built files: extra {sorted(staged - expected)[:8]} '
                         f'missing {sorted(expected - staged)[:8]}')
    for name in staged:
        if bodies[name] != (appsync / name.split('/', 1)[1]).read_bytes():
            raise SystemExit('addon entry differs from the built file: ' + name)
    leaked = [name for name in after if any(word in name for word in audio.FORBIDDEN)]
    if leaked:
        raise SystemExit('private Wi-Fi inputs in the addon: ' + ', '.join(leaked))

    # build-boot-runtime.py 560-583: keep every original module, append only absent hashes.
    hashes = runtime.addon_hashes(addon, work / 'signed-addon', audio.AUDIO_SYSTEM_PLUGINS, report['system_executables'])
    for relative in sorted(OWNER_FILES):
        cdhash = report['files'][relative]['cdhash']
        if cdhash not in hashes or runtime.verified_cdhash(work / 'signed-addon' / 'appsync' / relative) != cdhash:
            raise SystemExit(f'{relative}: CDHash {cdhash} did not survive the addon')
    missing = sorted(set(hashes) - known)
    candidate = work / 'owner-trust.bundle'
    if missing:
        runtime.script('trust-append-module.py', source / 'owner-trust.bundle', candidate, *missing)
    else:
        shutil.copy2(source / 'owner-trust.bundle', candidate)
    modules_after, known_after = audio.trust_hashes(candidate)
    if not set(hashes) <= known_after or not known <= known_after or modules_after != modules_before + bool(missing):
        raise SystemExit('the new owner trust bundle does not hold every addon and original hash')

    for json_report in source.glob('*.json'):
        shutil.copy2(json_report, out / json_report.name)
    addon.replace(out / 'gpuaddon.bin')
    candidate.replace(out / 'owner-trust.bundle')
    (out / 'appsync-service.json').write_bytes((appsync / 'report.json').read_bytes())
    (out / 'appsync-runtime.json').write_text(json.dumps(dict(
        appsync_tool='UniXNU scripts/appsync/build.py', target='ios27', build=report['build'],
        originals={k: v['sha256'] for k, v in report['originals'].items()},
        cdhashes={r: report['files'][r]['cdhash'] for r in sorted(OWNER_FILES)},
        system_executables=len(report['system_executables']), appended=missing,
        addon_bytes=(out / 'gpuaddon.bin').stat().st_size, addon_files=len(after), appsync_files=len(staged),
        trust_modules=modules_after), indent=2) + '\n')
    print(f'{out}: AppSync {report["files"]["lib/UniXNUAppSync.dylib"]["cdhash"]}, installd '
          f'{report["files"]["libexec/installd"]["cdhash"]}, SpringBoard {report["files"]["coreservices/SpringBoard.app/SpringBoard"]["cdhash"]}; '
          f'{len(staged)} AppSync files, {len(after)} total, {(out / "gpuaddon.bin").stat().st_size} bytes; {len(missing)} trust hashes '
          f'appended ({modules_before} -> {modules_after} modules)')


if __name__ == '__main__':
    main()
