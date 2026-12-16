#!/usr/bin/env python3
"""Read back BootLog's diagnostic export (package/BootDiagExport.c, diag=1) on wuji, where its export region is the pinned file
/data/unixnu/wuji-export.img (patch 0046: the 256 MiB just below the log window of the virtual userdata disk, file block 0 = region
block 0). UniXNU-sheng's reader fetches the same region from its Linux reader (read-sheng-log.py fetch); here Android reads the file.

  wuji-diag-read.py range LOG.bin            prints "OFFSET LENGTH" (bytes in wuji-export.img, 4 KiB aligned) or nothing
  wuji-diag-read.py unpack BLOB.bin LOG.bin OUT   unpacks the blob with read-sheng-log.py's unpack_export into OUT/diag/ and
                                              writes a PNG beside every screen-*.bgrx shot ("SHOT", u32 width, height, stride, BGRX rows)
"""
import importlib.util
import struct
import sys
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
BLOCK = 4096
EXPORT_BLOCKS = 65536   # ShengUfs kExportBlocks, the size of wuji-export.img


def reader():
    spec = importlib.util.spec_from_file_location('read_sheng_log', HERE / 'read-sheng-log.py')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def diag_range(log_path):
    blob = Path(log_path).read_bytes()
    if blob[:8] != b'SHLOG001':
        return None
    h = reader().header(blob)
    if not h.get('diag_bytes') or not h.get('export_below'):
        return None
    # The region starts export_below blocks below the window; the file covers the EXPORT_BLOCKS just below it.
    first = EXPORT_BLOCKS - h['export_below'] + h['diag_first']
    if first < 0 or first * BLOCK + h['diag_bytes'] > EXPORT_BLOCKS * BLOCK:
        raise SystemExit(f'diag export outside the export file: first {first} bytes {h["diag_bytes"]}')
    length = (h['diag_bytes'] + BLOCK - 1) // BLOCK * BLOCK
    return first * BLOCK, length, h['diag_bytes']


def png(path, width, height, rows):
    raw = b''.join(b'\0' + bytes(row) for row in rows)
    chunk = lambda kind, data: struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))
    path.write_bytes(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', width, height, 8, 2, 0, 0, 0)) +
                     chunk(b'IDAT', zlib.compress(raw, 6)) + chunk(b'IEND', b''))


def shots(directory):
    made = []
    for shot in sorted(directory.rglob('screen-*.bgrx')):
        data = shot.read_bytes()
        if data[:4] != b'SHOT':
            continue
        width, height, stride = struct.unpack_from('<III', data, 4)
        rows = []
        for y in range(height):
            line = data[16 + y * stride:16 + y * stride + width * 4]
            rows.append(bytes(b for x in range(width) for b in (line[4 * x + 2], line[4 * x + 1], line[4 * x])))
        out = shot.with_suffix('.png')
        png(out, width, height, rows)
        made.append(str(out))
    return made


def main():
    if len(sys.argv) == 3 and sys.argv[1] == 'range':
        found = diag_range(sys.argv[2])
        if found:
            print(found[0], found[1])
        return
    if len(sys.argv) == 5 and sys.argv[1] == 'unpack':
        found = diag_range(sys.argv[3])
        if not found:
            raise SystemExit('the log header names no diag export')
        blob = Path(sys.argv[2]).read_bytes()[:found[2]]
        out = Path(sys.argv[4])
        out.mkdir(parents=True, exist_ok=True)
        reader().unpack_export(blob, out, 'diag')
        for name in shots(out / 'diag'):
            print('shot', name)
        return
    raise SystemExit(__doc__)


if __name__ == '__main__':
    main()
