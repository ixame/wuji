#!/usr/bin/env python3
"""Merge the selected OS launchd job changes (board.toml's payload.runtime.launchd_job_environment, the Bluetooth runtime's
launchd_job_overrides) into the one merged OS launchd cache of a hand-built Data addon.

usage: stage-launchd-environment.py IN OUT --os-image SYSTEM.dmg [--work DIR] [--board board.toml] [--bluetooth-report FILE]
IN and OUT are directories holding gpuaddon.bin and owner-trust.bundle (package27.sh WUJI_GPU_ADDON); IN's addon already carries the
Wi-Fi layer (scripts/stage-wifi-runtime.py: daemons/ and xpc/launchd.plist with its detached signature). --bluetooth-report is the
report of scripts/stage-bluetooth-runtime.py (default: IN/bluetooth-service.json when IN has one); its launchd_job_overrides
(com.apple.BlueTool: UserName, EnableTransactions, EnablePressuredExit, ThrottleInterval) are merged. OUT gets both files, the
other *.json reports of IN, a new wifi-launchd-cache.json and launchd-environment.json; the build products stay in --work (default
OUT/work). Nothing here belongs in git.

This is UniXNU scripts/build-boot-runtime.py's one merge (lines 418-427: merge_launchd_cache(OS cache, Wi-Fi daemons, cache,
launchd_job_environment, the Bluetooth report's launchd_job_overrides), then sign_launchd_cache; native-ios27.md: "Wi-Fi and
Bluetooth share one signed cache and one appended trust module"), run by hand like stage-wifi-runtime.py because wuji builds its
GPU addon and owner trust outside payload.runtime. os_mount, merge_launchd_cache, sign_launchd_cache and addon_hashes are imported
unchanged, and the official addon-add-dir.py and trust-append-module.py do the writing:
  1. the owner jobs already in IN's addon (daemons/*.plist) are merged again into the OS's /System/Library/xpc/launchd.plist with
     the board's job environment and the Bluetooth overrides in one merge_launchd_cache call; every job the selection does not
     name must equal IN's cache, and every named job must equal IN's job with only the selected keys changed. A job of IN's cache
     that differs from the OS's but is no longer selected (an earlier environment, e.g. audiomxd's MallocStackLogging) goes back
     to the OS's job and is listed as reverted.
  2. sign it detached (sign_launchd_cache) and replace xpc/launchd.plist and its .sig in the addon (addon-add-dir.py)
  3. addon_hashes(..., system_bundles=AUDIO_SYSTEM_PLUGINS) and append only the CDHashes the trust bundle lacks (the new cache's)
The checks of stage-audio-runtime.py (NGPUADD2 header and the 64 MiB cap, every trust module as DarwinBoot parses it) run before
anything is written to OUT. At boot, patch 0062 mounts /private/var/ngpu/xpc over /System/Library/xpc as before."""
import argparse
import importlib.util
import json
from pathlib import Path
import plistlib
import shutil
import sys
try:
    import tomllib
except ModuleNotFoundError:   # Python < 3.11 (the system python3 is 3.9)
    raise SystemExit('needs Python 3.11+ for tomllib, e.g. /opt/homebrew/bin/python3.12')

root = Path(__file__).resolve().parents[1]
unixnu = root.parent / 'UniXNU'


sys.path.insert(0, str(Path(__file__).resolve().parent))
import appsync_executables  # noqa: E402

def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


runtime = load('build_boot_runtime', unixnu / 'scripts/build-boot-runtime.py')
writer = load('addon_add_dir', unixnu / 'scripts/addon-add-dir.py')
audio = load('stage_audio_runtime', root / 'scripts/stage-audio-runtime.py')
CACHE, SIGNATURE = 'xpc/launchd.plist', 'xpc/launchd.plist.sig'


def by_label(jobs):
    labels = {}
    for key, job in jobs.items():
        labels.setdefault(job.get('Label'), []).append(key)
    return labels


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('input', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('--os-image', type=Path, required=True, help='the OS system volume image (read-only; reused if attached)')
    parser.add_argument('--work', type=Path)
    parser.add_argument('--board', type=Path, default=root / 'board.toml')
    parser.add_argument('--bluetooth-report', type=Path, help='stage-bluetooth-runtime.py\'s bluetooth-service.json')
    args = parser.parse_args()
    source, out = args.input.resolve(), args.output.resolve()
    if source == out:
        raise SystemExit('OUT must differ from IN')
    environment = tomllib.loads(args.board.read_text())['payload']['runtime'].get('launchd_job_environment') or {}
    bluetooth_report = args.bluetooth_report or (source / 'bluetooth-service.json')
    overrides = {}
    if bluetooth_report.is_file():
        overrides = json.loads(bluetooth_report.read_text()).get('launchd_job_overrides') or {}
    elif args.bluetooth_report:
        raise SystemExit(f'{bluetooth_report}: not found')
    if not environment and not overrides:
        raise SystemExit(f'nothing to merge: no payload.runtime.launchd_job_environment in {args.board} and no Bluetooth '
                         'launchd_job_overrides')
    work = (args.work or out / 'work').resolve()
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    out.mkdir(parents=True, exist_ok=True)

    before = audio.addon_names(source / 'gpuaddon.bin')
    modules_before, known = audio.trust_hashes(source / 'owner-trust.bundle')
    entries = {name: body for name, _, body in writer.read(source / 'gpuaddon.bin')}
    if CACHE not in entries or SIGNATURE not in entries:
        raise SystemExit('IN has no merged launchd cache (run stage-wifi-runtime.py first)')
    daemons = work / 'daemons'
    daemons.mkdir()
    for name, body in entries.items():
        if name.startswith('daemons/') and name.endswith('.plist') and name.count('/') == 1:
            (daemons / name.split('/', 1)[1]).write_bytes(body)
    if not any(daemons.iterdir()):
        raise SystemExit('IN has no owner launchd jobs under daemons/')

    cache = work / 'xpc/launchd.plist'
    mount_work = work / 'launchd-cache'
    mount_work.mkdir()
    with runtime.os_mount(args.os_image, mount_work) as mount:
        stock = plistlib.loads((mount / 'System/Library/xpc/launchd.plist').read_bytes())['LaunchDaemons']
        report = runtime.merge_launchd_cache(mount / 'System/Library/xpc/launchd.plist', daemons, cache, environment or None,
                                             overrides or None)
    report.update(runtime.sign_launchd_cache(cache))

    # The new cache is IN's cache with only the selected keys of the selected jobs changed (plus earlier selections reverted).
    previous = plistlib.loads(entries[CACHE])
    merged = plistlib.loads(cache.read_bytes())
    if {k: v for k, v in previous.items() if k != 'LaunchDaemons'} != {k: v for k, v in merged.items() if k != 'LaunchDaemons'}:
        raise SystemExit('the merged cache differs from IN\'s outside LaunchDaemons')
    old_jobs, new_jobs = previous['LaunchDaemons'], merged['LaunchDaemons']
    if set(old_jobs) != set(new_jobs):
        raise SystemExit('the merged cache has other jobs than IN\'s: ' + ', '.join(sorted(set(old_jobs) ^ set(new_jobs))[:8]))
    labels = by_label(new_jobs)
    selected = set(environment) | set(overrides)
    for label in selected:
        if len(labels.get(label, [])) != 1:
            raise SystemExit(f'expected one job {label}, found {len(labels.get(label, []))}')
    reverted = []
    for key, job in new_jobs.items():
        label = job.get('Label')
        if label in selected:
            want = dict(old_jobs[key])
            if key in stock and old_jobs[key] != stock[key]:
                want = dict(stock[key])   # an earlier selection of the same job is replaced, not stacked
                reverted.append(label)
            if label in environment:
                want['EnvironmentVariables'] = dict(want.get('EnvironmentVariables', {}), **environment[label])
            want.update(overrides.get(label, {}))
            if job != want:
                raise SystemExit(f'{label}: the merged job differs from IN\'s by more than the selected keys')
        elif job != old_jobs[key]:
            if key in stock and job == stock[key]:
                reverted.append(label)
            else:
                raise SystemExit(f'{label}: changed although not selected')

    addon = work / 'launchd-addon.bin'
    runtime.script('addon-add-dir.py', source / 'gpuaddon.bin', addon, 'xpc', cache.parent)
    after = audio.addon_names(addon)
    if sorted(after) != sorted(before):
        raise SystemExit('addon-add-dir changed the entry set: ' + ', '.join(sorted(set(after) ^ set(before))[:8]))
    changed = sorted(name for name, _, body in writer.read(addon) if entries.get(name) != body)
    if changed != [CACHE, SIGNATURE]:
        raise SystemExit('addon entries other than the launchd cache changed: ' + ', '.join(changed[:8]))

    # As build-boot-runtime.py: keep every original module, append only absent hashes.
    hashes = runtime.addon_hashes(addon, work / 'signed-addon', audio.AUDIO_SYSTEM_PLUGINS, appsync_executables.find(addon, work))
    if report['cdhash'] not in hashes:
        raise SystemExit('the launchd cache CDHash is not in the addon hashes: ' + report['cdhash'])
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
    (out / 'wifi-launchd-cache.json').write_text(json.dumps(report, indent=2) + '\n')
    (out / 'launchd-environment.json').write_text(json.dumps(dict(
        job_environment=environment, job_overrides=overrides, reverted=sorted(set(reverted)), cdhash=report['cdhash'],
        appended=missing, addon_bytes=(out / 'gpuaddon.bin').stat().st_size, addon_files=len(after),
        trust_modules=modules_after), indent=2) + '\n')
    print(f'{out}: launchd cache {report["cdhash"]} ({report["original_jobs"]} OS jobs + {len(report["added_jobs"])}), '
          f'environment {environment}, overrides {overrides}, reverted {sorted(set(reverted))}; {len(missing)} trust hashes '
          f'appended ({modules_before} -> {modules_after} modules)')


if __name__ == '__main__':
    main()
