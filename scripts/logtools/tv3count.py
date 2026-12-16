import ctypes, struct, glob, os, sys, uuid, re, collections
lc = ctypes.CDLL('/usr/lib/libcompression.dylib')
lc.compression_decode_buffer.restype = ctypes.c_size_t
lc.compression_decode_buffer.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_int]
def dec(b):
    cap = len(b) * 40; out = ctypes.create_string_buffer(cap)
    n = lc.compression_decode_buffer(out, cap, b, len(b), None, 0x702); return out.raw[:n]
arch = sys.argv[1]
pat = re.compile(rb'failed activation: name = ([\w.]+), flags = 0x0, requestor = ([\w.]+)\[(\d+)\], error = (\d+)')
bymeta = collections.defaultdict(collections.Counter)
for sub in ('Persist', 'Special'):
    for f in sorted(glob.glob(f'{arch}/{sub}/*.tracev3')):
        d = open(f, 'rb').read()
        j = d.find(struct.pack('<I', 0x6102), 0, 256)
        if j < 0: continue
        boot = str(uuid.UUID(bytes=d[j+8:j+24]))[:8]
        i = 0
        while i + 16 <= len(d):
            tag, _, sz = struct.unpack_from('<IIQ', d, i)
            if tag == 0: break
            if tag == 0x600d:
                for m in pat.finditer(dec(d[i+16:i+16+sz])):
                    bymeta[boot][(m.group(1).decode(), m.group(2).decode(), int(m.group(4)))] += 1
            i = (i + 16 + sz + 7) & ~7
for b, c in bymeta.items():
    print(b, sum(c.values()), c.most_common(6))
