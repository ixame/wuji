#!/usr/bin/env python3
"""Write the IOAESAccelerator ABI fixture for iPadOS 27 (24A446): scripts/software-aes-24A446.json.

The schema is UniXNU-sheng's software-aes-26C5035r.json. The iPadOS kernelcache has no symbols, so every value is located and
checked here:
- vtable: the only IOCryptoAcceleratorFamily run of 181 signed pointers whose diversities are IOService's 168 (usb-xdci-24A446.json)
  followed by the 13 IOCryptoAccelerator/IOAESAccelerator diversities of the macOS fixture (the method names, so the discriminators,
  are the same); AppleS8000AES's vtable has the same prefix and one more slot.
- MetaClass constructor: OSMetaClass::OSMetaClass(this, name, IOCryptoAccelerator::gMetaClass, 0x120), so the instance size.
- IOAESAccelerator(const OSMetaClass *): calls the parent's constructor and stores this vtable.
- ~IOAESAccelerator (D2): the branch to the parent's destructor just before D1 (slot 0) and D0 (slot 1).
- gMetaClass: the adrp/add of getMetaClass (slot 7).
usage: gen-software-aes-24A446.py KERNELCACHE OUTPUT
"""
import hashlib
import json
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / '../UniXNU/kits/XnuPrelink'))
from kc_image import Image  # noqa: E402

raw = Path(sys.argv[1]).read_bytes()
img = Image(raw)
fix = img.fixups()
SHA = '38e6d9fa5f789b8228f4617ef4c6d2a3fd8ab564abdc9b62920f1db53fc1780a'
assert hashlib.sha256(raw).hexdigest() == SHA, 'the 24A446 kernelcache'
VT, COUNT, BASE = 0xfffffe0008312678, 181, 168
PURE = 0xfffffe000b5a7f7c   # __cxa_pure_virtual, legacy-display-24A446.json slot 214
IOSERVICE = [0x3771, 0x56b7]  # first diversities, checked below against the full run
slots = []
for i in range(COUNT):
    target, kind, _, diversity = fix[VT + 8 * i][:4]
    assert kind == 1, i
    slots.append((target, diversity))
assert not (fix.get(VT + 8 * COUNT) and fix[VT + 8 * COUNT][1] == 1), 'vtable ends at 181'
assert [d for _, d in slots[:2]] == IOSERVICE and PURE not in [t for t, _ in slots]


def word(va):
    return struct.unpack('<I', img.read(va, 4))[0]


def adrp_add(va):
    a, b = word(va), word(va + 4)
    assert a & 0x9f000000 == 0x90000000 and b & 0xff800000 == 0x91000000, hex(va)
    imm = ((a >> 29) & 3) | ((a >> 5) & 0x7ffff) << 2
    imm = imm - (1 << 21) if imm & (1 << 20) else imm
    return ((va & ~0xfff) + (imm << 12)) + ((b >> 10) & 0xfff)


def branch(va):
    w = word(va)
    assert w & 0x7c000000 == 0x14000000, hex(va)
    imm = w & 0x3ffffff
    imm = imm - (1 << 26) if imm & (1 << 25) else imm
    return va + 4 * imm


D1, D0, GET_META = slots[0][0], slots[1][0], slots[7][0]
D2 = D1 - 8
BTI = 0xd503245f
assert word(D2) == BTI and word(D1) == BTI and branch(D2 + 4) == branch(D1 + 4), 'D2 and D1 branch to the parent destructor'
CRYPTO_D2 = branch(D2 + 4)
assert word(GET_META) == BTI and word(GET_META + 12) == 0xd65f03c0
G_META = adrp_add(GET_META + 4)
META_C1 = D1 - 0xcc
assert word(META_C1) == BTI and word(META_C1 + 0x20) == 0x52802403, 'MetaClass constructor passes size 0x120'
CRYPTO_META = adrp_add(META_C1 + 0x18)
assert CRYPTO_META == G_META + 0x88
C2 = D1 - 0x78
assert word(C2) == BTI and (word(C2 + 0x10) >> 26) == 0x25, 'C2 calls the parent constructor'
assert adrp_add(C2 + 0x14) + 0x10 == VT, 'C2 stores this vtable'
CRYPTO_C2 = C2 + 0x10 + 4 * ((word(C2 + 0x10) & 0x3ffffff) - ((word(C2 + 0x10) & 0x2000000) << 1))
C1 = D1 - 0x40
assert adrp_add(C1 + 0x14) + 0x10 == VT
fixture = {
    'kernelcache_sha256': SHA,
    'collection_slide': '0x1f000000000',
    'vtable': hex(VT),
    'instance_size': '0x120',
    'slots': [[hex(t), hex(d)] for t, d in slots],
    'base_slots': BASE,
    'pure_target': hex(PURE),
    'bindings': {
        '__ZN16IOAESAcceleratorC2EPK11OSMetaClass': hex(C2),
        '__ZN16IOAESAcceleratorC1EPK11OSMetaClass': hex(C1),
        '__ZN16IOAESAcceleratorD2Ev': hex(D2),
        '__ZN16IOAESAcceleratorD1Ev': hex(D1),
        '__ZN16IOAESAcceleratorD0Ev': hex(D0),
        '__ZN16IOAESAccelerator10gMetaClassE': hex(G_META),
        '__ZTV16IOAESAccelerator': hex(VT - 0x10),
        '__ZNK16IOAESAccelerator12getMetaClassEv': hex(GET_META),
        '__ZN16IOAESAccelerator9MetaClassC1Ev': hex(META_C1),
        '__ZN19IOCryptoAccelerator10gMetaClassE': hex(CRYPTO_META),
        '__ZN19IOCryptoAcceleratorC2EPK11OSMetaClass': hex(CRYPTO_C2),
        '__ZN19IOCryptoAcceleratorD2Ev': hex(CRYPTO_D2),
    },
}
Path(sys.argv[2]).write_text(json.dumps(fixture, indent=1) + '\n')
print(f'IOAESAccelerator 24A446: vtable {VT:#x}, {COUNT} slots, gMetaClass {G_META:#x}, C2 {C2:#x}, D2 {D2:#x}')
