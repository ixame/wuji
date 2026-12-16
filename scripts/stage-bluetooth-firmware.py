#!/usr/bin/env python3
"""Stage wuji's pinned Bluetooth firmware under the kernel's Data addon prefix.

usage: stage-bluetooth-firmware.py OUT [--source DIR] [--fetch]
The command line and report of UniXNU-sheng scripts/stage-bluetooth-firmware.py (639d6a0), which sheng's
scripts/build-bluetooth-userspace.py (copied verbatim) runs: OUT/<prefix>/<name> for every file of firmware/bluetooth/manifest.json,
checked by size and SHA-256, and OUT/bluetooth-firmware.json. The prefix is package/BluetoothFirmware.h's SHENG_BT_FIRMWARE_PREFIX
("firmware/qca"), the directory package/QcaBtFirmware.c reads (/private/var/ngpu/firmware/qca/<name>).

wuji's controller is the WCN7860 Peach (chip family BRAHMA: brhbtfw20.tlv/.mbn, brhbtnv20.bin/.bNN), whose files are the tablet's own
(/vendor/bt_firmware/image, proprietary-files.txt) and are not in linux-firmware: the manifest has no repository, so --fetch cannot
fetch and only names what is missing. The files stay local (captures/wuji-fw/bt) and never enter git."""
import argparse
import hashlib
import json
from pathlib import Path
import re

root = Path(__file__).resolve().parents[1]
p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
p.add_argument('output', type=Path)
p.add_argument('--source', type=Path, default=root/'.cache/firmware/qca')
p.add_argument('--fetch', action='store_true', help='accepted for sheng\'s caller; Peach has no download source')
a = p.parse_args()
manifest = json.loads((root/'firmware/bluetooth/manifest.json').read_text())
prefix = re.search(r'^#define SHENG_BT_FIRMWARE_PREFIX "([^"]+)"$',
    (root/'package/BluetoothFirmware.h').read_text(), re.M).group(1)
if manifest.get('prefix', prefix) != prefix:
    raise SystemExit(f'firmware/bluetooth/manifest.json prefix {manifest["prefix"]} differs from BluetoothFirmware.h {prefix}')
staged = {}
missing = []
for name, expected in manifest['files'].items():
    if not re.fullmatch(r'brhbtfw[0-9a-f]{2}\.(tlv|mbn)|brhbtnv[0-9a-f]{2}\.(bin|b[0-9a-f]{2,4})', name):
        raise SystemExit('Unsupported Bluetooth firmware name: '+name)
    source = a.source/name
    if not source.is_file():
        missing.append(name)
        continue
    data = source.read_bytes()
    if len(data) != expected['bytes'] or hashlib.sha256(data).hexdigest() != expected['sha256']:
        raise SystemExit('Bluetooth firmware identity mismatch: '+name)
    staged[name] = data
if missing:
    raise SystemExit(f'Bluetooth firmware missing in {a.source}: {", ".join(missing)} (the tablet\'s /vendor/bt_firmware/image; '
                     'no download source' + (', --fetch has nothing to fetch' if a.fetch else '') + ')')
destination = a.output.resolve()/prefix
destination.mkdir(parents=True, exist_ok=True)
for name, data in staged.items():
    (destination/name).write_bytes(data)
report = dict(staged=True, firmware_prefix=prefix, files=manifest['files'], repository=manifest.get('repository'),
              commit=manifest.get('commit'), source=manifest.get('source'), hardware_verified=True,
              evidence='apfs-112..127 downloaded brhbtfw20.tlv and brhbtnv20.bin (BTFW.BRAHMA.2.0.1-00273-PATCHZ-1)')
(a.output/'bluetooth-firmware.json').write_text(json.dumps(report, indent=2)+'\n')
print('Staged Bluetooth firmware: '+str(destination))
