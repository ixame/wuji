#!/usr/bin/env python3
"""Add the iOS audio server plug-in layer (ShengAudio.driver and its trust; on wuji no system plug-in, AUDIO_SYSTEM_PLUGINS) to a
hand-built Data addon.

usage: stage-audio-runtime.py IN OUT --os-image SYSTEM.dmg [--work DIR]
IN and OUT are directories holding gpuaddon.bin and owner-trust.bundle (package27.sh WUJI_GPU_ADDON). OUT gets both, the other
*.json reports of IN, and audio-hal.json; the build products stay in --work (default OUT/work). Nothing here belongs in git: a
system plug-in listed in AUDIO_SYSTEM_PLUGINS is Apple's and would be read from the OS image at staging time only.

This is UniXNU scripts/build-boot-runtime.py's payload.runtime audio path (lines 370-382 and 560-583; audio_tool =
"scripts/build-sheng-audio-hal.py", audio_target = "arm64e-apple-ios27.0", audio_system_plugins = ["BTAudioHALPlugin.driver"] as
sheng's board.toml sets them; wuji's board.toml records them with audio_system_plugins = []), run by hand like
scripts/stage-wifi-runtime.py because wuji builds its GPU addon and owner trust outside payload.runtime. os_mount and
addon_hashes are imported unchanged, and the official addon-add-dir.py and trust-append-module.py do the writing:
  1. build-sheng-audio-hal.py WORK/audio arm64e-apple-ios27.0 (ad-hoc signed bundle + trust.json)
  2. addon-add-dir.py: audio/ShengAudio.driver, plus each AUDIO_SYSTEM_PLUGINS bundle from the OS unchanged (none on wuji)
  3. addon_hashes(..., system_bundles=AUDIO_SYSTEM_PLUGINS): an Apple bundle keeps its signature, which the host's strict check
     calls obsolete, so it would only be hashed; every other executable is verified
  4. append the CDHashes the trust bundle does not already have
At boot, patch 0068 mounts /private/var/ngpu/audio over /System/Library/Audio/Plug-Ins/HAL as a union: the OS's plug-ins stay
visible (UniXNU native-union-readdir-eof lists the covered directory too), so the board carries none of them; a carried copy is
listed twice. Before anything is written to OUT the result is checked as DarwinBoot checks it before XNU (no watchdog there): a
NGPUADD2 header whose size equals the file, under 64 MiB; every trust module parses, under 16 MiB; and the bundle, as extracted
from the addon, passes codesign --verify --strict."""
import argparse
import importlib.util
import json
from pathlib import Path
import shutil
import struct
import sys

AUDIO_TOOL = 'scripts/build-sheng-audio-hal.py'
AUDIO_TARGET = 'arm64e-apple-ios27.0'
# Empty on wuji: the 0068 overlay is a union, so the OS's own BTAudioHALPlugin.driver stays visible. A second copy made
# audiomxd load it twice and spin on 'failed activation com.apple.BTAudioHALPluginAccessories ... error 37' about 6000
# times a second, leaking ~100 B each, until jetsam killed it at 75 MB (apfs-125 unified log). sheng still lists it from before
# UniXNU edd7aff (union readdir continues into the lower directory). The addon extractor never deletes, so apfs-125's copy stayed
# on Data and kept the duplicate in apfs-126; patch 0070 removes it at boot.
AUDIO_SYSTEM_PLUGINS = ()
ADDON_CAP = 64 << 20      # DarwinBoot.c gpuaddon read cap
TRUST_CAP = 16 << 20      # DarwinBoot.c ValidTrustCaches cap
FORBIDDEN = ('join.txt', 'wlan_mac')   # private Wi-Fi inputs never ride along

root = Path(__file__).resolve().parents[1]
unixnu = root.parent / 'UniXNU'
spec = importlib.util.spec_from_file_location('build_boot_runtime', unixnu / 'scripts/build-boot-runtime.py')
runtime = importlib.util.module_from_spec(spec)
spec.loader.exec_module(runtime)


sys.path.insert(0, str(Path(__file__).resolve().parent))
import appsync_executables  # noqa: E402

def addon_names(path):
    data = path.read_bytes()
    if data[:8] != b'NGPUADD2' or len(data) < 24 or struct.unpack_from('<Q', data, 16)[0] != len(data):
        raise SystemExit(f'{path}: invalid GPU addon header')
    if len(data) >= ADDON_CAP:
        raise SystemExit(f'{path}: {len(data)} bytes, DarwinBoot reads at most {ADDON_CAP}')
    at, names = 24, []
    for _ in range(struct.unpack_from('<I', data, 8)[0]):
        length, _, _, packed = struct.unpack_from('<IIQQ', data, at)
        at += 24
        names.append(data[at:at + length - 1].decode())
        at += ((length + 7) & ~7) + ((packed + 7) & ~7)
    if at != len(data):
        raise SystemExit(f'{path}: entries do not end at the header size')
    return names


def trust_hashes(path):
    """Parse every module with DarwinBoot.c ValidTrustCaches' rules (a failure there ends the boot before XNU, with no watchdog):
    at most 128 modules, 4-byte aligned offsets, every module version 2 with 24-byte entries, hash type 1..4, CDHashes strictly
    ascending. Returns the module count and the known CDHashes."""
    data = path.read_bytes()
    if len(data) < 8 or len(data) > TRUST_CAP:
        raise SystemExit(f'{path}: {len(data)} bytes, outside 8..{TRUST_CAP} (the trust cap)')
    count = struct.unpack_from('<I', data)[0]
    if not count or count > 128 or count > (len(data) - 4) // 4:
        raise SystemExit(f'{path}: invalid module count {count}')
    offsets = list(struct.unpack_from(f'<{count}I', data, 4)) + [len(data)]
    if offsets[0] < 4 + 4 * count or offsets != sorted(offsets) or any(o & 3 for o in offsets[:-1]):
        raise SystemExit(f'{path}: invalid module table')
    known = set()
    for index in range(count):
        module = data[offsets[index]:offsets[index + 1]]
        if len(module) < 24:
            raise SystemExit(f'{path}: invalid trust module {index}')
        version, _, entries = struct.unpack_from('<I16sI', module)
        if version != 2 or len(module) != 24 + entries * 24:
            raise SystemExit(f'{path}: invalid trust module {index} (version {version})')
        hashes = [module[24 + i * 24:44 + i * 24] for i in range(entries)]
        if any(not 1 <= module[44 + i * 24] <= 4 for i in range(entries)) or \
                any(hashes[i - 1] >= hashes[i] for i in range(1, entries)):
            raise SystemExit(f'{path}: trust module {index}: hash type or order DarwinBoot refuses')
        known.update(h.hex() for h in hashes)
    return count, known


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
    before = addon_names(source / 'gpuaddon.bin')
    modules_before, known = trust_hashes(source / 'owner-trust.bundle')

    audio = work / 'audio'
    runtime.run(sys.executable, root / AUDIO_TOOL, audio, AUDIO_TARGET)
    hal = json.loads((audio / 'trust.json').read_text())['cdhash']
    plugin = audio / 'ShengAudio.driver'
    expected = {f'audio/ShengAudio.driver/{p.relative_to(plugin).as_posix()}' for p in plugin.rglob('*') if p.is_file()}

    addon = work / 'audio-addon.bin'
    system = {}
    mount_work = work / 'audio-os'
    mount_work.mkdir()
    with runtime.os_mount(args.os_image, mount_work) as mount:
        bundles = ['audio/ShengAudio.driver', plugin]
        for name in AUDIO_SYSTEM_PLUGINS:
            bundle = Path(mount) / 'System/Library/Audio/Plug-Ins/HAL' / name
            if not bundle.is_dir():
                raise SystemExit(f'{bundle}: not in the OS image')
            system[name] = runtime.bundle_cdhash(bundle)
            expected |= {f'audio/{name}/{p.relative_to(bundle).as_posix()}' for p in bundle.rglob('*') if p.is_file()}
            bundles += [f'audio/{name}', bundle]
        runtime.script('addon-add-dir.py', source / 'gpuaddon.bin', addon, *bundles)

    after = addon_names(addon)
    staged = {name for name in after if name.startswith('audio/')}
    if staged != expected:
        raise SystemExit(f'addon audio/ entries differ from the staged bundles: extra {sorted(staged - expected)[:8]}, '
                         f'absent {sorted(expected - staged)[:8]} (start from an addon without stale audio/ files)')
    if [name for name in before if not name.startswith('audio/')] != [name for name in after if not name.startswith('audio/')]:
        raise SystemExit('addon-add-dir changed entries outside audio/')
    leaked = [name for name in after if any(word in name for word in FORBIDDEN)]
    if leaked:
        raise SystemExit('private Wi-Fi inputs in the addon: ' + ', '.join(leaked))

    # As build-boot-runtime.py: keep every original module, append only absent hashes.
    signed = work / 'signed-addon'
    hashes = runtime.addon_hashes(addon, signed, AUDIO_SYSTEM_PLUGINS, appsync_executables.find(addon, signed.parent))
    runtime.run('codesign', '--verify', '--strict', signed / 'audio/ShengAudio.driver')
    if runtime.bundle_cdhash(signed / 'audio/ShengAudio.driver') != hal:
        raise SystemExit('ShengAudio.driver changed on its way through the addon')
    for needed in (hal, *system.values()):
        if needed not in hashes:
            raise SystemExit('an audio CDHash is not in the addon hashes: ' + needed)
    missing = sorted(set(hashes) - known)
    candidate = work / 'owner-trust.bundle'
    if missing:
        runtime.script('trust-append-module.py', source / 'owner-trust.bundle', candidate, *missing)
    else:
        shutil.copy2(source / 'owner-trust.bundle', candidate)
    modules_after, known_after = trust_hashes(candidate)
    if not set(hashes) <= known_after or not known <= known_after or modules_after != modules_before + bool(missing):
        raise SystemExit('the new owner trust bundle does not hold every addon and original hash')

    for report in source.glob('*.json'):
        shutil.copy2(report, out / report.name)
    addon.replace(out / 'gpuaddon.bin')
    candidate.replace(out / 'owner-trust.bundle')
    (out / 'audio-hal.json').write_text(json.dumps(dict(
        audio_tool=AUDIO_TOOL, audio_target=AUDIO_TARGET, audio_system_plugins=list(AUDIO_SYSTEM_PLUGINS), cdhash=hal,
        system_cdhashes=system, appended=missing, addon_bytes=(out / 'gpuaddon.bin').stat().st_size,
        addon_files=len(after), trust_modules=modules_after), indent=2) + '\n')
    print(f'{out}: ShengAudio.driver {hal}, ' + ', '.join(f'{k} {v}' for k, v in system.items()) +
          f'; {len(staged)} audio files, {len(after)} total, {(out / "gpuaddon.bin").stat().st_size} bytes; '
          f'{len(missing)} trust hashes appended ({modules_before} -> {modules_after} modules)')


if __name__ == '__main__':
    main()
