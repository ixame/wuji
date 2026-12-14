#!/usr/bin/env python3
"""Build a window's VerifiedRoot hash table (NAME.vroot) from its bytes on standard input.

    adb exec-out "su -c '/data/local/tmp/pinfile rawreadat FILE DEV OFFSET LEN 2>/dev/null'" | \
        scripts/wuji-vroot-table.py HEADER.bin OUT.vroot

The table is the SHA-256 of each 4 KiB block (kits/VerifiedRoot/tools/manifest.py). HEADER.bin is the signed policy
header of that window (scripts/policies/<profile>/<window>/manifest.header.bin, 160-byte header + signature): the
image and table digests are checked against it, so the table only comes out when the bytes are the ones the
policy signed. Exit status 0 only on a match.
"""
import hashlib
import struct
import sys

HEADER = struct.Struct('<8s4I2Q16s32s32s32sQ')


def main():
    header = open(sys.argv[1], 'rb').read()[:HEADER.size]
    magic, _, _, block, _, image_bytes, count, _, image_sha, table_sha, _, _ = HEADER.unpack(header)
    if magic != b'VROOT01\0' or block != 4096:
        sys.exit('not a VROOT01 header')
    image, table = hashlib.sha256(), hashlib.sha256()
    out = open(sys.argv[2], 'wb')
    stream = sys.stdin.buffer
    remaining, done = image_bytes, 0
    while remaining:
        want = min(4096, remaining)
        data = stream.read(want)
        while len(data) < want:
            more = stream.read(want - len(data))
            if not more:
                sys.exit(f'short stream at block {done}')
            data += more
        digest = hashlib.sha256(data).digest()
        image.update(data)
        table.update(digest)
        out.write(digest)
        remaining -= want
        done += 1
        if done % 262144 == 0:
            print(f'{done}/{count} blocks', file=sys.stderr, flush=True)
    out.close()
    ok = done == count and image.digest() == image_sha and table.digest() == table_sha
    print(f'blocks {done}/{count} image {"ok" if image.digest() == image_sha else "MISMATCH"} '
          f'table {"ok" if table.digest() == table_sha else "MISMATCH"}')
    sys.exit(0 if ok else 1)


if __name__ == '__main__':
    main()
