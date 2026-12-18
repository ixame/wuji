#!/usr/bin/env python3
"""wuji's own iPadOS partition: ShengUfs's official userdata layout in a GPT partition of its own ("unixnu", patch 0088).

The pinned-file scheme (wuji-vud.py, wuji-map.py) keeps the root image, tables, Data store and logs in files of Android's
/data, so wiping or reflashing Android's userdata destroys them. Here they live in a partition carved from the end of LUN 0
(userdata shrinks; nothing else moves), laid out as UniXNU's ShengUfs expects its userdata partition:

    block 0                 SHNGROOT v2 manifest (scripts/unixnu/userdata.py's layout)
    1 MiB ..                OS and SystemOS windows, then the OS.vroot and SystemOS.vroot hash tables (data objects), 1 MiB aligned
    (guard, 1024 blocks)
    Data store              ShengUfs places it so that it ends where the 1 GiB reserve begins (data-persist)
    reserve, 1 GiB:         wuji's console mirror (8192 blocks) and the file map (512 blocks) at its start,
                            BootLog's export region (65536 blocks) and log window (last 8192 blocks) at its end

The kernel (patches 0086 + 0088: wuji-map=<block> wuji-part=unixnu) still reads the map: here its VUD is the partition itself
(identity segments, read-only over the image and the map, writable elsewhere; ShengUfs writes only its own windows).

    wuji-partition.py gpt HEAD.bin TAIL.bin --gib 260 OUTDIR
        HEAD.bin: LUN 0 blocks 0..5 (dd if=/dev/block/sda bs=4096 count=6), TAIL.bin: its last 6 blocks. Writes OUTDIR/gpt-primary.bin
        (blocks 1..2: header and entry array), OUTDIR/gpt-backup.bin (the last 2 usable+backup blocks) and OUTDIR/gpt-plan.json.
        Only computes: writing them is the owner's step (see the plan's commands).
    wuji-partition.py layout GPT.bin OS.dmg SystemOS.dmg OS.vroot SystemOS.vroot SEED_STORE_BLOCKS OUTDIR [--name unixnu]
        GPT.bin: LUN 0 blocks 0..5 after the change. Writes OUTDIR/map.bin, OUTDIR/manifest.bin, OUTDIR/layout.json (boot args).
    wuji-partition.py stream OUTDIR | dd of=/dev/block/by-name/unixnu bs=1M
        The image (manifest, windows, tables), byte for byte as layout.json describes it; checks each source's sha256.
"""
import hashlib
import json
import struct
import sys
import uuid
import zlib
from pathlib import Path

BLOCK = 4096
MIB = 1 << 20
LOG_BLOCKS = 8192
EXPORT_BLOCKS = 65536
RESERVE_BLOCKS = 262144
GUARD_BLOCKS = 1024
CON_BLOCKS = 8192
MAP_BLOCKS = 512
LINUX_DATA = uuid.UUID('0fc63daf-8483-4772-8e79-3d69d8477de4').bytes_le


def gpt_parse(raw, at):
    head = bytearray(raw[at * BLOCK:at * BLOCK + BLOCK])
    if head[:8] != b'EFI PART':
        raise SystemExit(f'no GPT header at block {at}')
    size, hcrc = struct.unpack_from('<II', head, 12)
    check = bytearray(head[:size])
    check[16:20] = bytes(4)
    if zlib.crc32(check) != hcrc:
        raise SystemExit('GPT header CRC mismatch')
    return head, size


def entries(raw, base, head):
    entry_lba, count, esize, acrc = struct.unpack_from('<QIII', head, 72)
    at = (entry_lba - base) * BLOCK
    array = bytearray(raw[at:at + count * esize])
    if len(array) != count * esize or zlib.crc32(array) != acrc:
        raise SystemExit('GPT entry array missing or CRC mismatch')
    return array, count, esize


def name_of(e):
    return e[56:128].decode('utf-16-le').split('\0')[0]


def seal(head, size, array):
    struct.pack_into('<I', head, 88, zlib.crc32(array))
    struct.pack_into('<I', head, 16, 0)
    struct.pack_into('<I', head, 16, zlib.crc32(bytes(head[:size])))


def cmd_gpt(head_bin, tail_bin, gib, outdir):
    raw, tail = Path(head_bin).read_bytes(), Path(tail_bin).read_bytes()
    head, size = gpt_parse(raw, 1)
    current, backup, first_usable, last_usable = struct.unpack_from('<QQQQ', head, 24)
    tail_base = backup + 1 - len(tail) // BLOCK
    bhead, bsize = gpt_parse(tail, backup - tail_base)
    array, count, esize = entries(raw, 0, head)
    barray, _, _ = entries(tail, tail_base, bhead)
    if array != barray:
        raise SystemExit('primary and backup entry arrays differ: fix the GPT first')
    used = [i for i in range(count) if array[i * esize:i * esize + 16] != bytes(16)]
    names = {name_of(array[i * esize:(i + 1) * esize]): i for i in used}
    if 'unixnu' in names:
        raise SystemExit('a unixnu partition already exists')
    ud = names['userdata']
    e = array[ud * esize:(ud + 1) * esize]
    ud_first, ud_last = struct.unpack_from('<QQ', e, 32)
    if ud_last != last_usable:
        raise SystemExit('userdata does not end at the last usable block')
    blocks = gib * (1 << 30) // BLOCK
    new_first = (last_usable + 1 - blocks) // 256 * 256
    free = [i for i in range(count) if i not in used]
    if not free or new_first <= ud_first + (64 << 30) // BLOCK:
        raise SystemExit('no free GPT entry, or userdata would drop below 64 GiB')
    slot = free[0]
    struct.pack_into('<Q', array, ud * esize + 40, new_first - 1)
    guid = uuid.uuid4().bytes_le
    ne = bytearray(esize)
    ne[0:16], ne[16:32] = LINUX_DATA, guid
    struct.pack_into('<QQQ', ne, 32, new_first, last_usable, 0)
    ne[56:56 + 12] = 'unixnu'.encode('utf-16-le')
    array[slot * esize:(slot + 1) * esize] = ne
    seal(head, size, array)
    seal(bhead, bsize, array)
    entry_blocks = (count * esize + BLOCK - 1) // BLOCK
    out = Path(outdir)
    out.mkdir(parents=True, exist_ok=True)
    pad = lambda b: bytes(b) + bytes(-len(b) % BLOCK)
    (out / 'gpt-primary.bin').write_bytes(pad(head) + pad(array))           # LBA 1 .. 1 + entry_blocks
    b_entry_lba = struct.unpack_from('<Q', bhead, 72)[0]
    # LBA b_entry_lba .. backup as they are now (any blocks between the array and the header kept), array and header replaced
    region = bytearray(tail[(b_entry_lba - tail_base) * BLOCK:(backup + 1 - tail_base) * BLOCK])
    region[:len(pad(array))] = pad(array)
    region[-BLOCK:] = pad(bhead)
    (out / 'gpt-backup.bin').write_bytes(bytes(region))
    plan = {'lun0_blocks': backup + 1, 'userdata': [ud_first, new_first - 1], 'unixnu': [new_first, last_usable],
            'unixnu_gib': round((last_usable - new_first + 1) * BLOCK / (1 << 30), 2),
            'userdata_gib': round((new_first - ud_first) * BLOCK / (1 << 30), 2), 'unixnu_entry': slot,
            'unixnu_guid': str(uuid.UUID(bytes_le=guid)), 'primary_lba': 1, 'primary_blocks': 1 + entry_blocks,
            'backup_lba': b_entry_lba, 'backup_blocks': backup - b_entry_lba + 1,
            'commands': [f'dd if=gpt-primary.bin of=/dev/block/sda bs=4096 seek=1 conv=fsync',
                         f'dd if=gpt-backup.bin of=/dev/block/sda bs=4096 seek={b_entry_lba} conv=fsync']}
    (out / 'gpt-plan.json').write_text(json.dumps(plan, indent=1) + '\n')
    print(json.dumps(plan, indent=1))


def image_layout(os_dmg, sys_dmg, os_table, sys_table):
    """SHNGROOT v2 as scripts/unixnu/userdata.py writes it: windows from 1 MiB, then the data objects, each 1 MiB aligned."""
    rows, cursor = [], MIB
    for name, path, block, flags in (('OS', os_dmg, 512, 1), ('SystemOS', sys_dmg, 512, 1),
                                      ('OS.vroot', os_table, BLOCK, 3), ('SystemOS.vroot', sys_table, BLOCK, 3)):
        size = Path(path).stat().st_size
        rows.append(dict(name=name, path=str(Path(path).resolve()), offset=cursor, size=size, block=block, flags=flags))
        cursor += (size + MIB - 1) // MIB * MIB
    return rows, cursor


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        while chunk := f.read(8 * MIB):
            h.update(chunk)
    return h.hexdigest()


def cmd_layout(gpt_bin, os_dmg, sys_dmg, os_table, sys_table, store_blocks, outdir, name='unixnu'):
    raw = Path(gpt_bin).read_bytes()
    head, _ = gpt_parse(raw, 1)
    array, count, esize = entries(raw, 0, head)
    hits = [array[i * esize:(i + 1) * esize] for i in range(count) if name_of(array[i * esize:(i + 1) * esize]) == name]
    if len(hits) != 1:
        raise SystemExit(f'GPT.bin: {len(hits)} entries named {name}')
    first, last = struct.unpack_from('<QQ', hits[0], 32)
    guid = bytes(hits[0][16:32])
    P = last - first + 1
    rows, total = image_layout(os_dmg, sys_dmg, os_table, sys_table)
    for row in rows:
        rec = Path(row['path'] + '.json') if row['flags'] == 1 else None
        row['sha256'] = json.loads(rec.read_text())['sha256'] if rec and rec.is_file() else sha256_file(row['path'])
    image_blocks = total // BLOCK
    reserve = P - RESERVE_BLOCKS
    store_first = reserve - store_blocks
    if store_first < image_blocks + GUARD_BLOCKS:
        raise SystemExit(f'partition of {P} blocks too small: image {image_blocks} + guard + store {store_blocks} + reserve')
    con_first, map_first = reserve, reserve + CON_BLOCKS
    export_first, log_first = P - LOG_BLOCKS - EXPORT_BLOCKS, P - LOG_BLOCKS
    assert map_first + MAP_BLOCKS <= export_first
    header = bytearray(BLOCK)
    header[:8] = b'SHNGROOT'
    struct.pack_into('<IIQ', header, 8, 2, len(rows), total)
    for i, r in enumerate(rows):
        struct.pack_into('<32sQQII32s40s', header, 24 + 128 * i, r['name'].encode(), r['offset'], r['size'], r['block'], r['flags'],
                         bytes.fromhex(r['sha256']), bytes(40))
    header[4064:] = hashlib.sha256(bytes(header[:4064])).digest()
    # identity VUD over the whole partition: (vud_first, part_first, blocks, writable)
    segments = [(0, 0, image_blocks, 0), (image_blocks, image_blocks, map_first - image_blocks, 1),
                (map_first, map_first, MAP_BLOCKS, 0), (map_first + MAP_BLOCKS, map_first + MAP_BLOCKS, P - map_first - MAP_BLOCKS, 1)]
    root = [(0, 0, image_blocks)]
    con = [(0, con_first, CON_BLOCKS)]
    body = b''.join(struct.pack('<QQQQ', *s) for s in segments)
    body += b''.join(struct.pack('<QQQ', *r) for r in root)
    body += b''.join(struct.pack('<QQQ', *r) for r in con)
    body += bytes(-len(body) % BLOCK)
    map_bytes = BLOCK + len(body)
    mh = bytearray(BLOCK)
    struct.pack_into('<8sIIQQQ16sQIIIIQQ32s', mh, 0, b'WUJIMAP1', 1, BLOCK, map_bytes, first, last, guid, P,
                     len(segments), len(root), len(con), 0, image_blocks, CON_BLOCKS, hashlib.sha256(body).digest())
    mh[4064:] = hashlib.sha256(bytes(mh[:4064])).digest()
    out = Path(outdir)
    out.mkdir(parents=True, exist_ok=True)
    (out / 'manifest.bin').write_bytes(bytes(header))
    (out / 'map.bin').write_bytes(bytes(mh) + body)
    layout = dict(partition=name, first=first, last=last, blocks=P, image_bytes=total, image_blocks=image_blocks,
                  store_first=store_first, store_blocks=store_blocks, con_first=con_first, map_first=map_first,
                  export_first=export_first, log_first=log_first, rows=rows,
                  manifest_sha256=hashlib.sha256(bytes(header)).hexdigest(),
                  boot_args=[f'wuji-map={map_first}', f'wuji-part={name}'])
    (out / 'layout.json').write_text(json.dumps(layout, indent=1) + '\n')
    print(json.dumps({k: v for k, v in layout.items() if k != 'rows'}, indent=1))


def cmd_stream(outdir):
    layout = json.loads((Path(outdir) / 'layout.json').read_text())
    out = sys.stdout.buffer
    out.write((Path(outdir) / 'manifest.bin').read_bytes())
    written = BLOCK
    for r in layout['rows']:
        out.write(bytes(r['offset'] - written))
        written = r['offset']
        h = hashlib.sha256()
        with open(r['path'], 'rb') as f:
            while chunk := f.read(8 * MIB):
                h.update(chunk)
                out.write(chunk)
                written += len(chunk)
        if h.hexdigest() != r['sha256'] or written - r['offset'] != r['size']:
            raise SystemExit(f'{r["name"]}: source changed since layout')
    out.write(bytes(layout['image_bytes'] - written))
    out.flush()
    print(f'streamed {layout["image_bytes"]} bytes', file=sys.stderr)


def main():
    a = sys.argv[1:]
    if a[:1] == ['gpt'] and len(a) == 6 and a[3] == '--gib':
        cmd_gpt(a[1], a[2], int(a[4]), a[5])
    elif a[:1] == ['layout'] and len(a) in (8, 10):
        cmd_layout(*a[1:6], int(a[6]), a[7], *(a[9:10] if len(a) == 10 else []))
    elif a[:1] == ['stream'] and len(a) == 2:
        cmd_stream(a[1])
    else:
        sys.exit(__doc__)


if __name__ == '__main__':
    main()
