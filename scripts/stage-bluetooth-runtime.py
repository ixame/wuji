#!/usr/bin/env python3
"""Add the Bluetooth userspace layer (patched bluetoothd, BlueTool, QcaBTType0.dylib, the Peach firmware, trust) to a hand-built
Data addon.

usage: stage-bluetooth-runtime.py IN OUT --os-image SYSTEM.dmg [--work DIR] [--component QCABLUETOOTH] [--firmware-source DIR]
IN and OUT are directories holding gpuaddon.bin and owner-trust.bundle (package27.sh WUJI_GPU_ADDON). OUT gets both, the other
*.json reports of IN and bluetooth-service.json (the tool's report, with launchd_job_overrides); the build products stay in --work
(default OUT/work). Nothing here belongs in git: bluetoothd is Apple's, read from the OS image at staging time and patched there.

This is UniXNU scripts/build-boot-runtime.py's payload.runtime Bluetooth path (lines 388-409; bluetooth_tool =
"scripts/build-bluetooth-userspace.py", bluetooth_target = "ios27", as sheng's and wuji's board.toml set them), run by hand like
scripts/stage-wifi-runtime.py because wuji builds its GPU addon and owner trust outside payload.runtime. os_mount and addon_hashes
are imported unchanged, and the official addon-add-dir.py and trust-append-module.py do the writing:
  1. build-bluetooth-userspace.py WORK/bluetooth ios27 --os-root <mounted OS> (sheng's, verbatim: QcaBluetooth
     tools/build-userland.py patches the OS's /usr/sbin/bluetoothd, locked to SHA-256 cfd94854... (24A446) or 8b20ab44... (24C69, QcaBluetooth feat/ios27.3-24C69), keeps its identifier and
     entitlements, builds BlueTool and QcaBTType0.dylib; stage-bluetooth-firmware.py lays out the Peach firmware)
  2. addon-add-dir.py: every directory of the report (bluetooth-bin, bluetooth-lib, firmware/qca), each checked as the official
     builder checks it (relative, no ..)
  3. addon_hashes (every executable verified with codesign --verify --strict) and append the CDHashes the trust bundle lacks
The tool's launchd_job_overrides (com.apple.BlueTool) are not merged here: scripts/stage-launchd-environment.py
--bluetooth-report OUT/bluetooth-service.json puts them into the one signed xpc/launchd.plist with the Wi-Fi job, as
build-boot-runtime.py's single merge_launchd_cache call does. Run it next.
Before anything is written to OUT the checks of stage-audio-runtime.py run (NGPUADD2 header and the 64 MiB cap, every trust
module as DarwinBoot parses it, no private Wi-Fi input), plus: entries outside the report's prefixes unchanged, a firmware file
already in IN replaced only by identical bytes. At boot, patch 0071 (wuji-f 0x80) mounts /private/var/ngpu/bluetooth-lib over
/usr/lib and /private/var/ngpu/bluetooth-bin over /usr/sbin."""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import shutil
import sys

LOCKS = {'cfd94854d0a2efd3ca4a2de6e55349f43fd0d274a4b8bfa9937f29d9f7208cb1': '24A446',   # QcaBluetooth native-ios27.md
         '8b20ab44a337fe5565509cee6704beaf98e0231aed6fd7597386a372dc3cb33b': '24C69'}    # native_ios273.py
EXECUTABLES = ('bin/BlueTool', 'bin/bluetoothd', 'lib/QcaBTType0.dylib')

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


sys.path.insert(0, str(Path(__file__).resolve().parent))
import appsync_executables  # noqa: E402


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('input', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('--os-image', type=Path, required=True, help='the OS system volume image (read-only; reused if attached)')
    parser.add_argument('--work', type=Path)
    parser.add_argument('--component', type=Path, help='QcaBluetooth checkout (default: QCA_BLUETOOTH_DIR, drivers/QcaBluetooth, '
                                                         '../refs/QcaBluetooth)')
    parser.add_argument('--firmware-source', type=Path, default=root.parent / 'captures/wuji-fw/bt',
                        help='the tablet\'s /vendor/bt_firmware/image files (firmware/bluetooth/manifest.json)')
    args = parser.parse_args()
    source, out = args.input.resolve(), args.output.resolve()
    if source == out:
        raise SystemExit('OUT must differ from IN')
    component = args.component or next((p for p in (Path(os.environ['QCA_BLUETOOTH_DIR']) if os.environ.get('QCA_BLUETOOTH_DIR') else None,
                                                    root / 'drivers/QcaBluetooth', root.parent / 'refs/QcaBluetooth')
                                        if p and (p / 'include/qbt.h').is_file()), None)
    if not component:
        raise SystemExit('QcaBluetooth checkout not found (--component or QCA_BLUETOOTH_DIR)')
    work = (args.work or out / 'work').resolve()
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    out.mkdir(parents=True, exist_ok=True)
    before = audio.addon_names(source / 'gpuaddon.bin')
    before_bodies = {name: body for name, _, body in writer.read(source / 'gpuaddon.bin')}
    modules_before, known = audio.trust_hashes(source / 'owner-trust.bundle')

    bluetooth = work / 'bluetooth'
    mount_work = work / 'bluetooth-os'
    mount_work.mkdir()
    with runtime.os_mount(args.os_image, mount_work) as mount:
        runtime.run(sys.executable, root / 'scripts/build-bluetooth-userspace.py', bluetooth, 'ios27', '--os-root', mount,
                    '--component', Path(component).resolve(), '--firmware-source', args.firmware_source.resolve(),
                    env=dict(os.environ, PYTHONDONTWRITEBYTECODE='1'))
    report = json.loads((bluetooth / 'report.json').read_text())
    if report.get('native_input_sha256') not in LOCKS or not report.get('built'):
        raise SystemExit('bluetoothd is not a locked input (24A446 or 24C69): ' + str(report.get('native_input_sha256')))
    overrides = report.get('launchd_job_overrides') or {}
    if set(overrides) != {'com.apple.BlueTool'}:
        raise SystemExit('expected the BlueTool launchd override only: ' + ', '.join(overrides))
    directories, prefixes = [], []
    for prefix, relative in report['directories'].items():
        if (not prefix or Path(prefix).is_absolute() or '..' in Path(prefix).parts or
                Path(relative).is_absolute() or '..' in Path(relative).parts):
            raise SystemExit('invalid Bluetooth runtime directory')
        directories += [prefix, bluetooth / relative]
        prefixes.append(prefix.rstrip('/') + '/')
    if sorted(prefixes) != ['bluetooth-bin/', 'bluetooth-lib/', 'firmware/qca/']:
        raise SystemExit('unexpected Bluetooth runtime prefixes: ' + ', '.join(prefixes))

    addon = work / 'bluetooth-addon.bin'
    runtime.script('addon-add-dir.py', source / 'gpuaddon.bin', addon, *directories)
    after = audio.addon_names(addon)
    bodies = {name: body for name, _, body in writer.read(addon)}
    ours = lambda name: name.startswith(tuple(prefixes))
    if sorted(n for n in before if not ours(n)) != sorted(n for n in after if not ours(n)) or \
            any(bodies[n] != before_bodies[n] for n in after if not ours(n)):
        raise SystemExit('addon-add-dir changed entries outside the Bluetooth prefixes')
    expected = {p.rstrip('/') + '/' + f.relative_to(bluetooth / r).as_posix()
                for p, r in report['directories'].items() for f in (bluetooth / r).rglob('*') if f.is_file()}
    staged = {n for n in after if ours(n)}
    if staged != expected | {n for n in before if ours(n)}:
        raise SystemExit(f'addon Bluetooth entries differ from the staged files: extra {sorted(staged - expected)[:8]}')
    changed_firmware = [n for n in before if n.startswith('firmware/qca/') and bodies[n] != before_bodies[n]]
    if changed_firmware:
        raise SystemExit('firmware already in IN replaced by different bytes: ' + ', '.join(changed_firmware))
    leaked = [name for name in after if any(word in name for word in audio.FORBIDDEN)]
    if leaked:
        raise SystemExit('private Wi-Fi inputs in the addon: ' + ', '.join(leaked))

    # As build-boot-runtime.py: keep every original module, append only absent hashes.
    hashes = runtime.addon_hashes(addon, work / 'signed-addon', audio.AUDIO_SYSTEM_PLUGINS, appsync_executables.find(addon, work))
    names = {'bin/BlueTool': 'bluetooth-bin/BlueTool', 'bin/bluetoothd': 'bluetooth-bin/bluetoothd',
             'lib/QcaBTType0.dylib': 'bluetooth-lib/QcaBTType0.dylib'}
    for relative in EXECUTABLES:
        cdhash = report['files'][relative]['cdhash']
        if cdhash not in hashes or runtime.verified_cdhash(work / 'signed-addon' / names[relative]) != cdhash:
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
    (out / 'bluetooth-service.json').write_bytes((bluetooth / 'report.json').read_bytes())
    (out / 'bluetooth-runtime.json').write_text(json.dumps(dict(
        bluetooth_tool='scripts/build-bluetooth-userspace.py', bluetooth_target='ios27', component=str(component),
        native_input_sha256=report['native_input_sha256'], cdhashes={r: report['files'][r]['cdhash'] for r in EXECUTABLES},
        launchd_job_overrides=overrides, appended=missing, addon_bytes=(out / 'gpuaddon.bin').stat().st_size,
        addon_files=len(after), bluetooth_files=len(staged), trust_modules=modules_after), indent=2) + '\n')
    print(f'{out}: bluetoothd {report["files"]["bin/bluetoothd"]["cdhash"]}, BlueTool {report["files"]["bin/BlueTool"]["cdhash"]}, '
          f'QcaBTType0 {report["files"]["lib/QcaBTType0.dylib"]["cdhash"]}; {len(staged)} Bluetooth files, {len(after)} total, '
          f'{(out / "gpuaddon.bin").stat().st_size} bytes; {len(missing)} trust hashes appended ({modules_before} -> {modules_after} '
          f'modules); next: stage-launchd-environment.py --bluetooth-report {out / "bluetooth-service.json"}')


if __name__ == '__main__':
    main()
