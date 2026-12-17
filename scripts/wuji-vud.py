#!/usr/bin/env python3
"""Lay out wuji's virtual userdata disk (VUD) for UniXNU's ShengUfs, from pinned files of Android's /data.

ShengUfs expects one userdata partition holding, from block 0, the SHNGROOT manifest, the root windows and data
objects, and at its end a 1 GiB reserve whose last 8192 blocks are the log. wuji keeps Android's data, so these live in
pinned files (pinfile create; F2FS never moves them) and the kernel joins them by extent tables into one virtual disk:

    VUD block 0                   vroot file block 0     version 2 SHNGROOT manifest
    VUD blocks 1 .. R-1           root file blocks 1 ..  OS and SystemOS windows (the root file's own block 0, its v1
                                                         manifest, is left as it is: older images still boot)
    VUD blocks R .. R+T-1         vroot file blocks 1 .. OS.vroot and SystemOS.vroot hash tables
    (guard)
    VUD store blocks              data file              the persistent Data store (data-persist), ending where the
                                                         1 GiB reserve begins, as ShengUfs places it (optional)
    (unmapped export region)
    VUD last 8192 blocks          log file               BootLog's log window

    scripts/wuji-vud.py ROOT.json VROOT.json LOG.json OS.vroot SystemOS.vroot OUTDIR [DATA.json]

Only the log, data and export segments are writable. The optional 8th argument, the export file (256 MiB), backs BootLog's export region below the log window (diag=1 screenshots, crash reports, the unified log).

The JSON files are `pinfile extents FILE --json` (byte offsets, userdata-relative). Writes OUTDIR/wuji_vud.h for
bsd/dev/wuji_ufs.c, OUTDIR/vroot.img (the vroot file's contents: manifest block and tables) and OUTDIR/vud.json.
"""
import hashlib
import json
import struct
import sys
from pathlib import Path

BLOCK = 4096
LOG_BLOCKS = 8192            # ShengUfs kLogReserveBlocks
EXPORT_BLOCKS = 65536        # ShengUfs kExportBlocks: BootLog's export region, the 256 MiB just below the log window
RESERVE_BLOCKS = 262144      # ShengUfs default log-reserve (1024 MiB)
GUARD_BLOCKS = 1024          # ShengUfs requires partition - reserve >= image + 1024


def extents(path):
    data = json.loads(Path(path).read_text())
    rows = []
    for logical, physical, length, _flags in data['extents']:
        if logical % BLOCK or physical % BLOCK or length % BLOCK:
            raise SystemExit(f'{path}: extent not 4 KiB aligned')
        rows.append((logical // BLOCK, physical // BLOCK, length // BLOCK))
    rows.sort()
    at = 0
    for logical, _, length in rows:
        if logical != at:
            raise SystemExit(f'{path}: extents do not cover the file contiguously')
        at += length
    if at * BLOCK != data['size']:
        raise SystemExit(f'{path}: extents cover {at * BLOCK} of {data["size"]} bytes')
    return rows, data['size'] // BLOCK


def slice_extents(rows, first, count):
    """Physical runs of file blocks [first, first + count)."""
    out = []
    for logical, physical, length in rows:
        lo, hi = max(first, logical), min(first + count, logical + length)
        if lo < hi:
            out.append((lo, physical + (lo - logical), hi - lo))
    if sum(r[2] for r in out) != count:
        raise SystemExit('file range not covered by its extents')
    return out


def main():
    root_json, vroot_json, log_json, os_table, sys_table, outdir = sys.argv[1:7]
    store = extents(sys.argv[7]) if len(sys.argv) > 7 else None
    export = extents(sys.argv[8]) if len(sys.argv) > 8 else None
    if export and export[1] != EXPORT_BLOCKS:
        raise SystemExit(f'the export file must be {EXPORT_BLOCKS} blocks')
    out = Path(outdir)
    out.mkdir(parents=True, exist_ok=True)
    root, root_blocks = extents(root_json)
    vroot, vroot_blocks = extents(vroot_json)
    log, log_blocks = extents(log_json)
    if log_blocks != LOG_BLOCKS:
        raise SystemExit(f'the log file must be {LOG_BLOCKS} blocks')
    tables = [('OS.vroot', Path(os_table).read_bytes()), ('SystemOS.vroot', Path(sys_table).read_bytes())]
    # vroot file: block 0 manifest, then each table 1 MiB aligned in the VUD
    vroot_img = bytearray(BLOCK)
    objects = []
    for name, data in tables:
        while (root_blocks * BLOCK + len(vroot_img) - BLOCK) % (1 << 20):
            vroot_img += bytes(BLOCK)
        offset = root_blocks * BLOCK + len(vroot_img) - BLOCK
        objects.append((name, offset, len(data), hashlib.sha256(data).digest()))
        vroot_img += data
        vroot_img += bytes(-len(vroot_img) % BLOCK)
    table_blocks = len(vroot_img) // BLOCK - 1
    if 1 + table_blocks > vroot_blocks:
        raise SystemExit(f'the vroot file needs {1 + table_blocks} blocks, it has {vroot_blocks}')
    image_blocks = root_blocks + table_blocks
    data_blocks = store[1] if store else 0
    total = image_blocks + GUARD_BLOCKS + data_blocks + RESERVE_BLOCKS
    # windows: the root file's v1 manifest, offsets unchanged (VUD blocks 1.. are the root file's blocks 1..)
    manifest = Path(root_json).with_suffix('.manifest.bin')
    old = manifest.read_bytes() if manifest.is_file() else None
    if old is None or old[:8] != b'SHNGROOT':
        raise SystemExit(f'{manifest}: the root file\'s block 0 (pinfile rawread ROOT DEV 4096) is needed')
    version, count, _ = struct.unpack_from('<IIQ', old, 8)
    if version != 1:
        raise SystemExit('expected the root file to carry a version 1 manifest')
    windows = [old[24 + 128 * i:24 + 128 * (i + 1)] for i in range(count)]
    header = bytearray(BLOCK)
    header[:8] = b'SHNGROOT'
    struct.pack_into('<IIQ', header, 8, 2, count + len(objects), image_blocks * BLOCK)
    for index, entry in enumerate(windows):
        header[24 + 128 * index:24 + 128 * (index + 1)] = entry
    for index, (name, offset, size, digest) in enumerate(objects, start=count):
        struct.pack_into('<32sQQII32s40s', header, 24 + 128 * index, name.encode(), offset, size, BLOCK, 3, digest, bytes(40))
    header[4064:4096] = hashlib.sha256(bytes(header[:4064])).digest()
    vroot_img[:BLOCK] = header
    (out / 'vroot.img').write_bytes(vroot_img)
    # segments: (vud_first, part_first, blocks, writable)
    segments = []
    segments += [(0, p, n, 0) for (_, p, n) in slice_extents(vroot, 0, 1)]
    segments += [(f, p, n, 0) for (f, p, n) in slice_extents(root, 1, root_blocks - 1)]
    segments += [(root_blocks + f - 1, p, n, 0) for (f, p, n) in slice_extents(vroot, 1, table_blocks)]
    if store:
        store_first = total - RESERVE_BLOCKS - data_blocks
        segments += [(store_first + f, p, n, 1) for (f, p, n) in slice_extents(store[0], 0, data_blocks)]
    if export:
        export_first = total - LOG_BLOCKS - EXPORT_BLOCKS
        segments += [(export_first + f, p, n, 1) for (f, p, n) in slice_extents(export[0], 0, EXPORT_BLOCKS)]
    segments += [(total - LOG_BLOCKS + f, p, n, 1) for (f, p, n) in slice_extents(log, 0, LOG_BLOCKS)]
    # The kernel looks segments up by binary search (patch 0086): sorted by VUD block, none overlapping.
    segments.sort()
    for (a, _, n, _), (b, _, _, _) in zip(segments, segments[1:]):
        if a + n > b:
            raise SystemExit(f'VUD segments overlap at block {b}')
    lines = ['/* Generated by scripts/wuji-vud.py: the virtual userdata disk of the pinned root, vroot and log files. */',
             '#define WUJI_VUD_BLOCKS %dULL' % total,
             '#define WUJI_VUD_SEGMENTS %d' % len(segments),
             'static const struct wuji_vud_segment wuji_vud[WUJI_VUD_SEGMENTS] = {']
    lines += ['\t{ %dULL, %dULL, %dULL, %d },' % s for s in segments]
    lines += ['};', '']
    (out / 'wuji_vud.h').write_text('\n'.join(lines))
    # The same table for the runtime file map (scripts/wuji-map.py, patch 0086), which replaces the compiled-in header.
    (out / 'segments.json').write_text(json.dumps(dict(blocks=total, segments=segments)) + '\n')
    record = dict(blocks=total, image_blocks=image_blocks, root_blocks=root_blocks, table_blocks=table_blocks,
                  log_first=total - LOG_BLOCKS, data_blocks=data_blocks,
                  export_first=(total - LOG_BLOCKS - EXPORT_BLOCKS) if export else None,
                  data_first=(total - RESERVE_BLOCKS - data_blocks) if store else None, segments=len(segments),
                  objects=[dict(name=n, offset=o, size=s, sha256=d.hex()) for n, o, s, d in objects],
                  vroot_img_bytes=len(vroot_img), vroot_img_sha256=hashlib.sha256(vroot_img).hexdigest())
    (out / 'vud.json').write_text(json.dumps(record, indent=2) + '\n')
    print(json.dumps(record))


if __name__ == '__main__':
    main()
