"""Read the attached Wuji Android DT and KGSL tables. No register or fuse access."""
import argparse
import json
import struct
import subprocess
from pathlib import Path


def android(command):
    return subprocess.check_output(['adb', 'exec-out', "su -c '" + command + "'"], timeout=12)


def words(data):
    return [v for v, in struct.iter_unpack('>I', data)]


def capture():
    root = '/proc/device-tree/soc/qcom,kgsl-3d0@3d00000'
    kgsl = '/sys/class/kgsl/kgsl-3d0/'
    chip, = words(android('cat ' + root + '/qcom,chipid'))
    if chip != 0x44050a01 or android('cat ' + kgsl + 'gpu_model').strip() != b'Adreno840v2':
        raise ValueError('Unexpected GPU')
    active = sorted(map(int, android('cat ' + kgsl + 'gpu_available_frequencies').split()))
    initial = int(android('cat ' + kgsl + 'default_pwrlevel'))
    ddr = words(android('cat ' + root + '/qcom,bus-table-ddr'))
    gm = words(android('cat ' + root + '/../qcom,gmu@3d37000/qcom,gmu-freq-table'))
    if len(gm) != 8 or len(ddr) != 12 or not 0 <= initial < len(active):
        raise ValueError('Unexpected DDR or GMU layout')
    # One line per OPP. The optional ACD property is absent at the lowest frequencies.
    text = android('cd ' + root + """/qcom,gpu-pwrlevel-bins || exit 1
for d in qcom,gpu-pwrlevels-*; do
  for f in "$d"/qcom,gpu-pwrlevel@*; do
    echo "$d"
    (cat "$f"/qcom,gpu-freq "$f"/qcom,level "$f"/qcom,bus-freq "$f"/qcom,bus-min "$f"/qcom,bus-max &&
     if test -f "$f"/qcom,acd-level; then cat "$f"/qcom,acd-level; fi) | od -An -tx1 -v | tr -d " \\n"
    echo
  done
done""").decode().splitlines()
    tables = {}
    if len(text) % 2:
        raise ValueError('Truncated device tree')
    for key, line in zip(text[::2], text[1::2]):
        row = words(bytes.fromhex(line))
        if len(row) == 5:
            row.append(0)
        hz, level, bus, lo, hi, acd = row
        if not 1 <= lo <= bus <= hi < len(ddr):
            raise ValueError('Bad bandwidth range')
        tables.setdefault(key, []).append(dict(hz=hz, level=level, acd=acd, bw=bus, bw_min=lo, bw_max=hi))
    matching = {k: sorted(t, key=lambda r: r['hz']) for k, t in tables.items()
                if sorted(r['hz'] for r in t) == active}
    if not matching or len({json.dumps(t) for t in matching.values()}) != 1:
        raise ValueError('No unambiguous frequency/voltage/bandwidth table for KGSL')
    return dict(chipid=hex(chip), matching=sorted(matching), initial_hz=active[::-1][initial],
                ddr_kbps=ddr, gmu=list(zip(gm[::2], gm[1::2])), gpu=next(iter(matching.values())))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--compare', type=Path, help='reject differences from a saved JSON capture')
    args = parser.parse_args()
    report = json.dumps(capture(), indent=2)
    if args.compare and json.loads(report) != json.loads(args.compare.read_text()):
        raise SystemExit('Wuji GPU profile differs from the captured table')
    print(report)
