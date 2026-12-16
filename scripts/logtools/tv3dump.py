# Decompress tracev3 chunksets (bv41 LZ4 via libcompression) of one boot and write raw decompressed blobs per file.
import ctypes, struct, glob, os, sys, uuid
lc = ctypes.CDLL('/usr/lib/libcompression.dylib')
lc.compression_decode_buffer.restype = ctypes.c_size_t
lc.compression_decode_buffer.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_int]
ALG = 0x702
def lz4(b, cap):
    out = ctypes.create_string_buffer(cap)
    n = lc.compression_decode_buffer(out, cap, b, len(b), None, ALG)
    return out.raw[:n]
arch, boot, outdir = sys.argv[1], uuid.UUID(sys.argv[2]), sys.argv[3]
os.makedirs(outdir, exist_ok=True)
for sub in ('Persist', 'Special', 'Signpost', 'HighVolume'):
    for f in sorted(glob.glob(f'{arch}/{sub}/*.tracev3')):
        d = open(f, 'rb').read()
        j = d.find(struct.pack('<I', 0x6102), 0, 256)
        if j < 0 or uuid.UUID(bytes=d[j+8:j+24]) != boot: continue
        i = 0; parts = []
        while i + 16 <= len(d):
            tag, sub_, sz = struct.unpack_from('<IIQ', d, i)
            if tag == 0: break
            body = d[i+16:i+16+sz]
            if tag == 0x600d:
                usz, = struct.unpack_from('<I', body, 4) if body[:4] == b'bv41' else (len(body) * 12,)
                parts.append(lz4(body, max(usz * 2, 1 << 20)))
            else:
                parts.append(body)
            i = (i + 16 + sz + 7) & ~7
        name = f'{outdir}/{sub}-{os.path.basename(f)}.bin'
        open(name, 'wb').write(b''.join(parts))
        print(name, sum(map(len, parts)))
