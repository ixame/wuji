#!/usr/bin/env python3
"""Add the Wi-Fi userspace layer (supplicant, its launchd job in the OS launchd cache, trust) to a hand-built Data addon.

usage: stage-wifi-runtime.py IN OUT --os-image SYSTEM.dmg [--work DIR]
IN and OUT are directories holding gpuaddon.bin and owner-trust.bundle (package27.sh WUJI_GPU_ADDON). OUT gets both, plus
wifi-service.json and wifi-launchd-cache.json; the build products stay in --work (default OUT/work). Nothing here belongs in git.

This is UniXNU scripts/build-boot-runtime.py's payload.runtime Wi-Fi path (wifi_tool = "scripts/build-wifi-userspace.py",
wifi_target = "ios27", wifi_launchd_cache = true, wifi_bin_prefix = "wifi-bin", as sheng and aston set it), run by hand because
wuji builds its GPU addon and owner trust outside payload.runtime. Its functions (os_mount, merge_launchd_cache, sign_launchd_cache,
addon_hashes) are imported unchanged, and the official addon-add-dir.py and trust-append-module.py do the writing:
  1. build-wifi-userspace.py WORK/wifi ios27
  2. merge the job into the OS's /System/Library/xpc/launchd.plist (every stock job kept), sign it detached
  3. addon-add-dir.py: wifi-bin (bin/), etc/wifi, daemons, xpc (+ the report's firmware prefix, only with UNIXNU_WIFI_JOIN)
  4. append the CDHashes the trust bundle does not already have (the supplicant and the cache's detached signature)
At boot, patch 0062 mounts /private/var/ngpu/xpc over /System/Library/xpc and /private/var/ngpu/wifi-bin over /usr/libexec.
If Bluetooth later needs launchd_job_overrides, they go into this same cache (there is one xpc/launchd.plist)."""
import argparse
import importlib.util
import json
from pathlib import Path
import shutil
import struct
import sys

root = Path(__file__).resolve().parents[1]
unixnu = root.parent / 'UniXNU'
spec = importlib.util.spec_from_file_location('build_boot_runtime', unixnu / 'scripts/build-boot-runtime.py')
runtime = importlib.util.module_from_spec(spec)
spec.loader.exec_module(runtime)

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

wifi = work / 'wifi'
runtime.run(sys.executable, root / 'scripts/build-wifi-userspace.py', wifi, 'ios27')
report = json.loads((wifi / 'report.json').read_text())
extra = []
if report.get('firmware_prefix'):
    extra += [report['firmware_prefix'], wifi / 'firmware']
cache_work = work / 'launchd-cache'
cache_work.mkdir()
with runtime.os_mount(args.os_image, cache_work) as mount:
    cache_report = runtime.merge_launchd_cache(mount / 'System/Library/xpc/launchd.plist', wifi / 'daemons',
                                               wifi / 'xpc/launchd.plist')
cache_report.update(runtime.sign_launchd_cache(wifi / 'xpc/launchd.plist'))
extra += ['xpc', wifi / 'xpc']
(out / 'wifi-launchd-cache.json').write_text(json.dumps(cache_report, indent=2) + '\n')

addon = work / 'wifi-addon.bin'
runtime.script('addon-add-dir.py', source / 'gpuaddon.bin', addon, 'wifi-bin', wifi / 'bin', 'etc/wifi', wifi / 'etc/wifi',
               report.get('daemons_prefix', 'daemons'), wifi / 'daemons', *extra)

# As build-boot-runtime.py: keep every original module, append only absent hashes.
hashes = runtime.addon_hashes(addon, work / 'signed-addon')
trust = (source / 'owner-trust.bundle').read_bytes()
count = struct.unpack_from('<I', trust)[0]
offsets = list(struct.unpack_from(f'<{count}I', trust, 4)) + [len(trust)]
known = set()
for index in range(count):
    module = trust[offsets[index]:offsets[index + 1]]
    version, _, entries = struct.unpack_from('<I16sI', module)
    stride = {0: 20, 1: 22, 2: 24}.get(version)
    if stride is None or len(module) != 24 + entries * stride:
        raise SystemExit('invalid original trust module')
    known.update(module[24 + i * stride:44 + i * stride].hex() for i in range(entries))
missing = sorted(set(hashes) - known)
for needed in (report['cdhash'], cache_report['cdhash']):
    if needed not in missing and needed not in known:
        raise SystemExit('a Wi-Fi CDHash is not in the addon hashes: ' + needed)
candidate = work / 'owner-trust.bundle'
if missing:
    runtime.script('trust-append-module.py', source / 'owner-trust.bundle', candidate, *missing)
else:
    shutil.copy2(source / 'owner-trust.bundle', candidate)
addon.replace(out / 'gpuaddon.bin')
candidate.replace(out / 'owner-trust.bundle')
(out / 'wifi-service.json').write_bytes((wifi / 'report.json').read_bytes())
print(f'{out}: supplicant {report["cdhash"]}, launchd cache {cache_report["cdhash"]} '
      f'({cache_report["original_jobs"]} OS jobs + {len(cache_report["added_jobs"])}), {len(missing)} trust hashes appended')
