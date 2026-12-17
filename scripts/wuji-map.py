#!/usr/bin/env python3
"""Write a unit's file map (patch 0086): where its pinned files are, read by the kernel at boot instead of compiled-in tables.

    scripts/wuji-map.py GPT.bin SEGMENTS.json ROOT.json CON.json MAP.json OUT.bin

GPT.bin      the first blocks of UFS LUN 0 (4 KiB blocks: protective MBR, GPT header, entry array), read on Android with
             `dd if=/dev/block/sda bs=4096 count=8` (read only); the userdata entry gives the partition's first and last LBA
             and its unique GUID, which the kernel compares with the live GPT.
SEGMENTS.json  scripts/wuji-vud.py's segments.json (the virtual userdata disk: root, vroot tables, Data store, export, log).
ROOT.json, CON.json, MAP.json
             `pinfile extents FILE --json` of /data/unixnu/ipados27-root.img, wuji-con.img and wuji-map.img itself. The map
             file must be one extent (a 2 MiB pinned file is one F2FS section): its first block goes to wuji-map=<block>.

OUT.bin is the map (a 4 KiB header and the tables, see struct wuji_map_header in patch 0086), to be written into the map file
with `pinfile rawwrite /data/unixnu/wuji-map.img USERDATA_DEV all --yes < OUT.bin`. Prints the boot argument.
Nothing in it is secret: block numbers and a partition GUID; it is still per unit and stays out of git.
"""
import hashlib
import json
import struct
import sys
import zlib
from pathlib import Path

BLOCK = 4096
CON_BLOCKS = 8192
USERDATA_TYPE = bytes.fromhex('e6e7811b0df59b41a7392aeef8da3335')   # GPT byte order, as the kernel checks it


def gpt_userdata(raw):
    head = raw[BLOCK:2 * BLOCK]
    if head[:8] != b'EFI PART':
        raise SystemExit('GPT.bin: no GPT header at block 1 (4 KiB blocks expected)')
    size = struct.unpack_from('<I', head, 12)[0]
    hcrc = struct.unpack_from('<I', head, 16)[0]
    check = bytearray(head[:size])
    check[16:20] = bytes(4)
    if zlib.crc32(check) != hcrc:
        raise SystemExit('GPT.bin: header CRC mismatch')
    entry_lba, count, esize, acrc = struct.unpack_from('<QIII', head, 72)
    array = raw[entry_lba * BLOCK:entry_lba * BLOCK + count * esize]
    if len(array) != count * esize or zlib.crc32(array) != acrc:
        raise SystemExit('GPT.bin: entry array missing or CRC mismatch (read more blocks)')
    found = None
    for i in range(count):
        e = array[i * esize:(i + 1) * esize]
        name = e[56:128].decode('utf-16-le').split('\0')[0]
        if name == 'userdata':
            if found or e[:16] != USERDATA_TYPE:
                raise SystemExit('GPT.bin: userdata entry ambiguous or of another type')
            first, last = struct.unpack_from('<QQ', e, 32)
            found = (first, last, e[16:32])
    if not found:
        raise SystemExit('GPT.bin: no userdata entry')
    return found


def file_extents(path, want_blocks=None):
    data = json.loads(Path(path).read_text())
    rows, at = [], 0
    for logical, physical, length, _flags in sorted(data['extents']):
        if logical % BLOCK or physical % BLOCK or length % BLOCK or logical != at * BLOCK:
            raise SystemExit(f'{path}: extents not 4 KiB aligned or not contiguous')
        rows.append((logical // BLOCK, physical // BLOCK, length // BLOCK))
        at += length // BLOCK
    if at * BLOCK != data['size'] or (want_blocks and at != want_blocks):
        raise SystemExit(f'{path}: extents cover {at} blocks')
    return rows, at


def main():
    gpt, seg_json, root_json, con_json, map_json, out = sys.argv[1:7]
    first, last, guid = gpt_userdata(Path(gpt).read_bytes())
    part_blocks = last - first + 1
    seg = json.loads(Path(seg_json).read_text())
    root, root_blocks = file_extents(root_json)
    con, _ = file_extents(con_json, CON_BLOCKS)
    mapx, _ = file_extents(map_json)
    if len(mapx) != 1:
        raise SystemExit(f'{map_json}: the map file has {len(mapx)} extents; it must be one')
    segments = sorted(tuple(s) for s in seg['segments'])
    for (a, p, n, w), nxt in zip(segments, segments[1:] + [None]):
        if n <= 0 or w not in (0, 1) or a + n > seg['blocks'] or p + n > part_blocks or (nxt and a + n > nxt[0]):
            raise SystemExit('segments: unsorted, overlapping or outside the disk')
    body = b''.join(struct.pack('<QQQQ', *s) for s in segments)
    body += b''.join(struct.pack('<QQQ', *r) for r in root)
    body += b''.join(struct.pack('<QQQ', *r) for r in con)
    body += bytes(-len(body) % BLOCK)
    map_bytes = BLOCK + len(body)
    if map_bytes > 4 << 20 or map_bytes > mapx[0][2] * BLOCK:
        raise SystemExit(f'map of {map_bytes} bytes does not fit')
    header = bytearray(BLOCK)
    struct.pack_into('<8sIIQQQ16sQIIIIQQ32s', header, 0, b'WUJIMAP1', 1, BLOCK, map_bytes, first, last, guid, seg['blocks'],
                     len(segments), len(root), len(con), 0, root_blocks, CON_BLOCKS, hashlib.sha256(body).digest())
    header[4064:] = hashlib.sha256(bytes(header[:4064])).digest()
    Path(out).write_bytes(bytes(header) + body)
    print(json.dumps(dict(map_bytes=map_bytes, segments=len(segments), root_extents=len(root), con_extents=len(con),
                          vud_blocks=seg['blocks'], boot_arg=f'wuji-map={mapx[0][1]}')))


if __name__ == '__main__':
    main()
