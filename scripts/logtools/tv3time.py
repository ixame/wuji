import ctypes, struct, glob, sys, uuid, re, collections
lc = ctypes.CDLL('/usr/lib/libcompression.dylib')
lc.compression_decode_buffer.restype = ctypes.c_size_t
lc.compression_decode_buffer.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_int]
def dec(b):
    cap = len(b) * 40; out = ctypes.create_string_buffer(cap)
    n = lc.compression_decode_buffer(out, cap, b, len(b), None, 0x702); return out.raw[:n]
arch, boot = sys.argv[1], uuid.UUID(sys.argv[2])
pats = [(k, re.compile(v.encode())) for k, v in [
    ('loop', r'failed activation: name = com\.apple\.BTAudioHALPluginAccessories, flags = 0x0, requestor = audiomxd\[(\d+)\]'),
    ('spawn', r'Successfully spawned audiomxd\[(\d+)\]'),
    ('peerBT', r'com\.apple\.BTAudioHALPlugin\.xpc\.peer\[(\d+)\]'),
    ('peerAcc', r'com\.apple\.BTAudioHALPluginAccessories\.peer\[(\d+)\]'),
    ('start', r'Starting XPC client for com\.apple\.AudioAccessoryCommunication\.xpc()'),
    ('sheng', r'ShengAudioDevice()'),
    ('cbdev', r'PerformDeviceRequest start: CBDevice ShengAudioDevice()'),
    ('exited', r'exited due to SIGKILL[^\n]{0,40}|audiomxd\[(\d+)\][^\n]{0,20}exited')]]
res = collections.defaultdict(lambda: [None, None, 0])
for sub in ('Persist', 'Special'):
    for f in sorted(glob.glob(f'{arch}/{sub}/*.tracev3')):
        d = open(f, 'rb').read(); j = d.find(struct.pack('<I', 0x6102), 0, 256)
        if j < 0 or uuid.UUID(bytes=d[j+8:j+24]) != boot: continue
        i = 0
        while i + 16 <= len(d):
            tag, _, sz = struct.unpack_from('<IIQ', d, i)
            if tag == 0: break
            if tag == 0x600d:
                cs = dec(d[i+16:i+16+sz]); k = 0
                while k + 16 <= len(cs):
                    t2, _, s2 = struct.unpack_from('<IIQ', cs, k)
                    if t2 == 0: break
                    body = cs[k+16:k+16+s2]
                    if t2 in (0x6001, 0x6004) and len(body) >= 32:
                        base, = struct.unpack_from('<Q', body, 24 if t2 == 0x6001 else 16)
                        name0 = 'fh' if t2 == 0x6001 else 'sd'
                        sec = base * 625 / 12 / 1e9
                        for name, p in pats:
                            for m in p.finditer(body):
                                key = (name0 + ':' + name, m.group(1).decode() if m.lastindex else '')
                                r = res[key]
                                r[0] = sec if r[0] is None else min(r[0], sec); r[1] = sec if r[1] is None else max(r[1], sec); r[2] += 1
                    k = (k + 16 + s2 + 7) & ~7
            i = (i + 16 + sz + 7) & ~7
for key in sorted(res, key=lambda k: res[k][0]):
    a, b, n = res[key]; print(f'{key[0]:12} {key[1]:>5}  first {a:8.1f}s  last {b:8.1f}s  n={n}')
