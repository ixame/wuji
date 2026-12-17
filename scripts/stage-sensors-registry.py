#!/usr/bin/env python3
"""Pack the tablet's sensor configuration and registry for package/WujiFastrpcFiles.c.

usage: stage-sensors-registry.py SENSORS.tar OUT_DIR
SENSORS.tar (made on the tablet, never in git: proprietary files and this device's calibration):
  cd / && tar cf - mnt/vendor/persist/sensors vendor/etc/sensors/config vendor/etc/sensors/sns_reg_config
Writes OUT_DIR/qcom/sensors/registry.bin; then UniXNU/scripts/addon-add-dir.py IN.bin OUT.bin firmware OUT_DIR.
Archive: "WSNSREG1", u32 count, u32 0, then per file u32 path size with its NUL, u32 data size, path, data, each padded to 8."""
import struct
import sys
import tarfile
from pathlib import Path

if len(sys.argv) != 3:
    raise SystemExit(__doc__)
KEEP = ('mnt/vendor/persist/sensors/registry/', 'vendor/etc/sensors/')
pad = lambda b: b + bytes(-len(b) % 8)
body, names = [], []
with tarfile.open(sys.argv[1]) as tar:
    for member in sorted((m for m in tar if m.isfile()), key=lambda m: m.name):
        if not member.name.startswith(KEEP):
            continue
        path = ('/' + member.name).encode() + b'\0'
        data = tar.extractfile(member).read()
        if len(path) > 256 or len(data) > 1 << 20:
            raise SystemExit(f'{member.name}: too long')
        body.append(struct.pack('<II', len(path), len(data)) + pad(path) + pad(data))
        names.append(member.name)
if 'vendor/etc/sensors/sns_reg_config' not in names or len(names) > 900:
    raise SystemExit(f'{len(names)} files: not the sensors archive')
out = Path(sys.argv[2]) / 'qcom/sensors/registry.bin'
out.parent.mkdir(parents=True, exist_ok=True)
out.write_bytes(b'WSNSREG1' + struct.pack('<II', len(names), 0) + b''.join(body))
print(f'{out}: {len(names)} files, {out.stat().st_size} bytes')
