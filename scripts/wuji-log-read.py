#!/usr/bin/env python3
"""Decode the wuji persistent log (patch 0035) read raw from the pinned file /data/unixnu/wuji-log.img.

    adb exec-out su -c '/data/local/tmp/pinfile rawread /data/unixnu/wuji-log.img /dev/block/by-name/userdata' > log.bin
    scripts/wuji-log-read.py log.bin [console.txt]

Block 0: "WUJILOG1", u32 version, u32 ring_bytes, u64 total, u64 seq, u64 boot_id, u64 lost, u32 errors,
u32 final, char tag[32]. Blocks 1..: ring of the console stream, byte n at ring offset n % ring_bytes.
Prints the header as JSON; writes the console text (oldest first) to the second argument or stdout.
"""
import json
import struct
import sys

HEADER = struct.Struct('<8sIIQQQQII32s')
BLOCK = 4096


def decode(raw):
    magic, version, ring_bytes, total, seq, boot_id, lost, errors, final, tag = HEADER.unpack_from(raw, 0)
    if magic != b'WUJILOG1':
        return None, b''
    ring = raw[BLOCK:BLOCK + ring_bytes]
    if total <= ring_bytes:
        text = ring[:total]
    else:
        start = total % ring_bytes
        text = ring[start:] + ring[:start]
    header = dict(version=version, ring_bytes=ring_bytes, total=total, seq=seq, boot_id=boot_id, lost=lost,
                  errors=errors, final=bool(final), tag=tag.split(b'\0')[0].decode(errors='replace'),
                  wrapped=total > ring_bytes)
    return header, text


def main():
    raw = open(sys.argv[1], 'rb').read()
    header, text = decode(raw)
    if header is None:
        print(json.dumps(dict(valid=False)))
        return 1
    print(json.dumps(header))
    if len(sys.argv) > 2:
        open(sys.argv[2], 'wb').write(text)
    else:
        sys.stdout.buffer.write(text)
    return 0


if __name__ == '__main__':
    sys.exit(main())
