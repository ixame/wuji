#!/usr/bin/env python3
"""Stage the WCN7860 ("Peach v2") Wi-Fi firmware for the Data addon, checked against firmware/peach/manifest.json.

usage: stage-wifi-firmware.py OUT [--firmware DIR]
Writes OUT/<prefix>/<name> for every manifest file (prefix = package/WifiFirmware.h SHENG_WIFI_FIRMWARE_PREFIX, firmware/qcom/peach)
and OUT/wifi-firmware.json. DIR defaults to $WUJI_WIFI_FW or ~/code/unixnu/captures/wuji-wifi/fw/peach (the tablet's
/vendor/firmware_mnt/image/peach). The part of UniXNU-sheng's scripts/build-wifi-userspace.py that stages firmware, for Peach and with
no download: the files exist only on the device. wlan_mac.bin is not in the manifest and is never staged."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil

root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('output', type=Path)
parser.add_argument('--firmware', type=Path, default=Path(os.environ.get('WUJI_WIFI_FW') or
                    Path.home() / 'code/unixnu/captures/wuji-wifi/fw/peach'))
args = parser.parse_args()
prefix = re.search(r'^#define SHENG_WIFI_FIRMWARE_PREFIX "([^"]+)"$', (root / 'package/WifiFirmware.h').read_text(), re.M).group(1)
manifest = json.loads((root / 'firmware/peach/manifest.json').read_text())
if manifest['prefix'] != prefix:
    raise SystemExit(f'manifest prefix {manifest["prefix"]} != WifiFirmware.h {prefix}')
out = args.output.resolve()
target = out / prefix
shutil.rmtree(target, ignore_errors=True)
target.mkdir(parents=True)
for name, expected in manifest['files'].items():
    if '/' in name or name == 'wlan_mac.bin':
        raise SystemExit(f'unsupported firmware name {name}')
    data = (args.firmware / name).read_bytes()
    if len(data) != expected['bytes'] or hashlib.sha256(data).hexdigest() != expected['sha256']:
        raise SystemExit(f'{name}: differs from firmware/peach/manifest.json')
    (target / name).write_bytes(data)
(out / 'wifi-firmware.json').write_text(json.dumps({'prefix': prefix, 'files': manifest['files']}, indent=2) + '\n')
print(f'{target}: {len(manifest["files"])} files')
