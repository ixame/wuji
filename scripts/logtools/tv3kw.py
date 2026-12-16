import ctypes, struct, glob, sys, uuid, collections
lc = ctypes.CDLL('/usr/lib/libcompression.dylib')
lc.compression_decode_buffer.restype = ctypes.c_size_t
lc.compression_decode_buffer.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_int]
def dec(b):
    cap = len(b) * 40; out = ctypes.create_string_buffer(cap)
    n = lc.compression_decode_buffer(out, cap, b, len(b), None, 0x702); return out.raw[:n]
arch = sys.argv[1]; kws = [k.encode() for k in sys.argv[2:]]
order = []; c = collections.defaultdict(collections.Counter)
for sub in ('Persist', 'Special'):
    for f in sorted(glob.glob(f'{arch}/{sub}/*.tracev3')):
        d = open(f, 'rb').read(); j = d.find(struct.pack('<I', 0x6102), 0, 256)
        if j < 0: continue
        boot = str(uuid.UUID(bytes=d[j+8:j+24]))[:8]
        if boot not in order: order.append(boot)
        i = 0
        while i + 16 <= len(d):
            tag, _, sz = struct.unpack_from('<IIQ', d, i)
            if tag == 0: break
            if tag == 0x600d:
                blob = dec(d[i+16:i+16+sz])
                for k in kws: c[boot][k] += blob.count(k)
            i = (i + 16 + sz + 7) & ~7
print('boot', *[k.decode()[:22] for k in kws], sep='\t')
for b in order: print(b, *[c[b][k] for k in kws], sep='\t')
