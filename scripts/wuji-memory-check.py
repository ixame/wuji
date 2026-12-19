"""Check a wuji lab window against a captured Android memory map, offline.

Only a necessary condition. Does not infer a SKU, validate UEFI ownership,
enable a new profile or authorize using an image on a different device.
"""
import argparse
import os
import hashlib
import mmap
import subprocess
import re
import struct
from pathlib import Path

BASE = 0x8C0000000
MIB = 1 << 20
MARGIN = 256 * MIB


def coverage_end(entries):
    end = BASE
    for lo, hi in sorted(entries):
        if lo > end:
            break
        end = max(end, hi)
    return end


def limit(dt, system, excluded):
    end = min(coverage_end(dt), coverage_end(system))
    for lo, hi in excluded:
        if hi > BASE:
            end = min(end, max(BASE, lo))
    return end


def read_map(directory):
    dt, denied = [], []
    for lo, length in struct.iter_unpack('>QQ', (directory / 'reg.bin').read_bytes()):
        if lo + length > 1 << 64:
            raise ValueError('invalid DT range')
        if length:
            dt.append((lo, lo + length))
    for line in (directory / 'reserved.txt').read_text().splitlines():
        _, start, stop = line.split()
        a, b = int(start, 0), int(stop, 0)
        if a > b:
            raise ValueError('reversed reserved-memory range')
        if a < b:
            denied.append((a, b))
    if not denied:
        raise ValueError('missing DT reservations')
    return check_iomem(dt, denied, (directory / 'iomem.txt').read_text())


def check_iomem(dt, denied, text):
    system = []
    for line in text.splitlines():
        if not line.strip():
            continue
        m = re.fullmatch(r'\s*([0-9a-fA-F]+)-([0-9a-fA-F]+)\s*:\s*(.+)', line)
        if not m:
            raise ValueError('invalid iomem line')
        a, b = int(m[1], 16), int(m[2], 16) + 1
        if b <= a:
            raise ValueError('invalid iomem range')
        (system if m[3] == 'System RAM' else denied).append((a, b))
    return limit(dt, system, denied)


def check_boot(image, serial):
    """Refuse the expanded ADT on an unverified Android layout before clearing logs."""
    with image.open('rb') as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as data:
        def attribute(key, value):
            return data.find(key.ljust(32, b'\0') + struct.pack('<IQ', 8, value)) >= 0
        large = (attribute(b'darwinboot-memory-size', 12 << 30),
                 attribute(b'dram-size', (12 << 30) + MARGIN))
        if not any(large):
            return
        if not all(large) or not attribute(b'dram-base', BASE):
            raise SystemExit('REJECT: inconsistent Wuji 16 GB ADT')
    if not serial:
        raise SystemExit('REJECT: start the 12 GiB RAM boot from Android for the memory check')

    def read(path):
        return subprocess.check_output(['adb', '-s', serial, 'exec-out',
                                        os.environ.get('WUJI_SU', 'su') + " -c 'cat " + path + "'"], timeout=12)

    reg = read('/proc/device-tree/memory/reg')
    # Exact 16 GB DT layout used in the 24A446 trials. Recheck movable reservations below.
    if hashlib.sha256(reg).hexdigest() != '6211c6413daba8443ba83fb1e4cde9997384d31029147737194bacce2076db71':
        raise SystemExit('REJECT: unverified physical RAM map, do not boot the 16 GB image')
    dt = [(a, a + n) for a, n in struct.iter_unpack('>QQ', reg)]
    if check_iomem(dt, [], read('/proc/iomem').decode()) < BASE + (12 << 30) + MARGIN:
        raise SystemExit('REJECT: Android RAM does not cover the expanded high bank')
    print('Wuji 16 GB map and 12 GiB plus loader headroom checked')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--boot', action='store_true', help='check a RAM boot image against live Android')
    parser.add_argument('--serial', default='')
    parser.add_argument('capture', type=Path)
    parser.add_argument('gib', type=int, nargs='?', choices=(6, 8, 10, 12))
    args = parser.parse_args()
    if args.boot:
        check_boot(args.capture, args.serial)
        raise SystemExit(0)
    if args.gib is None:
        parser.error('offline checking requires a window in GiB')
    end = read_map(args.capture)
    required = BASE + (args.gib << 30) + MARGIN
    print(f'base={BASE:#x}, contiguous_end={end:#x}, required_end={required:#x}')
    if end < required:
        raise SystemExit('REJECT: window plus margin not fully covered')
    print(f'Android map covers {args.gib} GiB + 256 MiB, headroom={(end-required)/MIB:.2f} MiB')
