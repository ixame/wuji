"""Fit a finished Wuji menu image into the tablet's 96 MiB boot slot. Never modifies the source image.

The payload FAT (192 MiB, ramdisk of the Android v0 boot image) is encoded as UniXNU's packed FAT (UNXNFAT1: independent
1 MiB UEFI-compressed chunks, scripts/unixnu/ramdisk.py, the official bootimg.image.ramdisk_compression = "uefi-chunks";
UniXNURamDiskDxe in wuji's firmware reads it with a 1 MiB cache). Kernel (BootShim + firmware) and header stay as they are;
only ramdisk_size and the v0 id change. The result is decoded again and compared with the source FAT.

  pack_menu.py SOURCE.img DEST.img [--limit BYTES]
"""
import argparse
import hashlib
import struct
import sys
import tempfile
from pathlib import Path

HOME = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(HOME/'UniXNU/scripts'))
from unixnu import ramdisk  # noqa: E402

ROOTS = [HOME/'uefi-wuji/Mu_Basecore', *sorted((HOME/'UniXNU/out/feeds').glob('mu_basecore-*'))]
BOOT_SIZE = 100663296          # Both TB324ZC boot partitions have this size.
MARGIN = 1 << 20            # the partition's tail stays free (AVB footer, vbmeta)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('source', type=Path)
    p.add_argument('destination', type=Path)
    p.add_argument('--limit', type=int, default=BOOT_SIZE - MARGIN)
    a = p.parse_args()
    if a.destination.exists():
        raise SystemExit('refusing to overwrite an existing image')
    src = a.source.read_bytes()
    magic, kernel, _, size, _, second, _, _, page, version = struct.unpack_from('<8s9I', src)
    if magic != b'ANDROID!' or page != 4096 or second or version:
        raise SystemExit('expected an Android v0 boot image')
    up = lambda n: (n + page - 1) // page * page
    base = page + up(kernel)
    if base + size != len(src):
        raise SystemExit('unexpected layout')
    fat = src[base:base + size]
    with tempfile.TemporaryDirectory(dir=a.destination.parent) as work:
        work = Path(work)
        (work/'fat').write_bytes(fat)
        ramdisk.encode(work/'fat', work/'packed', *ROOTS)
        packed = (work/'packed').read_bytes()
        ramdisk.decode(work/'packed', work/'check', *ROOTS)
        if (work/'check').read_bytes() != fat:
            raise SystemExit('packed FAT does not decode to the source FAT')
    header = bytearray(src[:page])
    struct.pack_into('<I', header, 16, len(packed))
    digest = hashlib.sha1()
    for blob in (src[page:page + kernel], packed, b''):
        digest.update(blob)
        digest.update(struct.pack('<I', len(blob)))
    header[576:608] = digest.digest() + bytes(12)
    out = bytes(header) + src[page:base] + packed + bytes(-len(packed) % page)
    if len(out) > a.limit:
        raise SystemExit(f'{len(out)} bytes > limit {a.limit}')
    a.destination.write_bytes(out)
    a.destination.chmod(0o600)
    print(a.destination, len(out), 'bytes, ramdisk', len(fat), '->', len(packed),
          hashlib.sha256(out).hexdigest())


if __name__ == '__main__':
    main()
