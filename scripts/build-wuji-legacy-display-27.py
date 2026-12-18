#!/usr/bin/env python3
"""Bind the owned GOP backend to the original IOMobileFramebufferLegacy of the iPadOS 27 (24A446) fileset.

The class ABI (vtable targets and diversities, instance size, field offsets, original bindings) comes from the reviewed fixture
legacy-display-24A446.json. The kernel is arm64e: every vtable entry of the owned subclass must carry the diversity the original
callers authenticate with, so every original slot is declared under a name whose discriminator is that slot's diversity. Original
code is bound at its fileset address plus the collection slide; no original instruction or vtable is changed.
"""
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
from kernel_target import ARCH, IOS_VERSION, TRIPLE
# The OS profile's build selects the class fixtures: the reviewed iPadOS 27 ones (24A446, and 24C69 ported from them by
# port-abi-fixture.py), or the macOS 27.3 ones that gen-board-abi.py writes from the symbols of the macOS collection.
BUILD = os.environ.get('UNIXNU_IPSW_BUILD') or '24A446'
MACOS = os.environ.get('UNIXNU_XNU_TARGET') == 'macosx'
FIXTURES = ('legacy-display', 'software-aes', 'hid-device', 'usb-xdci')
missing = [f'{name}-{BUILD}.json' for name in FIXTURES if not Path(__file__).resolve().with_name(f'{name}-{BUILD}.json').is_file()]
if ARCH != 'arm64e' or IOS_VERSION.split('.')[0] != '27' or (MACOS and BUILD != '26C5035r') or (not MACOS and missing):
    raise SystemExit(f'This Legacy display builder supports arm64e iPadOS 27 builds with class fixtures and macOS 27.3 '
                     f'(26C5035r); {BUILD} lacks {", ".join(missing) or "nothing"}.')
ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/native-legacy-display'
OUT.mkdir(parents=True, exist_ok=True)
sys.path.insert(0, str(ROOT / 'kits/XnuPrelink'))
ABI_PATH = Path(__file__).resolve().with_name(f'legacy-display-{BUILD}.json')
abi = json.loads(ABI_PATH.read_text())
# IOService's vtable length in this kernel and the pure-virtual target of the collection: fixed for iPadOS 27, recorded
# in the fixture for macOS.
BASE = abi.get('base_slots', 168)
slide = int(abi['collection_slide'], 16)
# Original targets are fixed collection addresses. XnuPrelink recomputes the
# BTI/B adapter displacement after placing native text; no prior build is needed.
slots = [(int(t, 16), int(d, 16)) for t, d in abi['slots']]
D, R, N = abi['display'], abi['request'], abi.get('notify', {})


def run(cmd, **kw):
    return subprocess.check_output([str(x) for x in cmd], timeout=300, **kw)


def require(v, why):
    if not v:
        raise SystemExit(why)


def sha(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest()


def discriminator(name):
    """clang ptrauth_string_discriminator: SipHash-2-4 with the fixed key, modulo 0xffff, plus one."""
    mask = (1 << 64) - 1
    rotl = lambda x, b: ((x << b) | (x >> (64 - b))) & mask  # noqa: E731
    key = bytes([0xb5, 0xd4, 0xc9, 0xeb, 0x79, 0x10, 0x4a, 0x79, 0x6f, 0xec, 0x8b, 0x1b, 0x42, 0x87, 0x81, 0xd4])
    k0, k1 = struct.unpack('<2Q', key)
    v = [0x736f6d6570736575 ^ k0, 0x646f72616e646f6d ^ k1, 0x6c7967656e657261 ^ k0, 0x7465646279746573 ^ k1]

    def rounds(n):
        for _ in range(n):
            v[0] = (v[0] + v[1]) & mask; v[1] = rotl(v[1], 13) ^ v[0]; v[0] = rotl(v[0], 32)
            v[2] = (v[2] + v[3]) & mask; v[3] = rotl(v[3], 16) ^ v[2]
            v[0] = (v[0] + v[3]) & mask; v[3] = rotl(v[3], 21) ^ v[0]
            v[2] = (v[2] + v[1]) & mask; v[1] = rotl(v[1], 17) ^ v[2]; v[2] = rotl(v[2], 32)
    data = name.encode()
    full = len(data) & ~7
    for i in range(0, full, 8):
        m = struct.unpack_from('<Q', data, i)[0]
        v[3] ^= m; rounds(2); v[0] ^= m
    b = len(data) << 56 & mask
    for i, c in enumerate(data[full:]):
        b |= c << (8 * i)
    v[3] ^= b; rounds(2); v[0] ^= b; v[2] ^= 0xff; rounds(4)
    return (v[0] ^ v[1] ^ v[2] ^ v[3]) % 0xffff + 1


# Prototypes of the original slots the owned backend overrides or calls; every other slot is an opaque dispatch target.
PROTOTYPES = {
    'isMainDisplay': 'bool isMainDisplay()', 'getDotPitch': 'IOReturn getDotPitch(uint32_t *)',
    'supportedFrameInfo': 'IOReturn supportedFrameInfo(uint32_t,uint32_t *,char *,uint32_t *)=0',
    'getDisplayDimensions': 'void getDisplayDimensions(uint32_t *,uint32_t *)', 'startHardware': 'bool startHardware()',
    'kickSwapQueue': 'void kickSwapQueue()', 'completeCurrentSwap': 'void completeCurrentSwap()',
    'validateSwap': 'bool validateSwap(const OriginalLegacySwapRequest *)',
    'getRefreshAttributes': 'bool getRefreshAttributes(uint64_t *,bool)',
    'collectCompletionReports': 'IOReturn collectCompletionReports(uint32_t,void *,uint32_t *,uint32_t)=0',
    'applyStateRequest': 'int applyStateRequest(OriginalLegacyStateRequest *,bool)',
    # Slot 366: swap_wait_gated calls it (this only, result logged) after a swap waited 5 s, then cancels its own queue (slot 367).
    'cancelSwapsAfterTimeout': 'bool cancelSwapsAfterTimeout()',
    # Slot 316 initializes optional family state and returns void; x0 is not an IOSurface result.
    'create_default_fb_surface': 'void create_default_fb_surface()'}
# A macOS fixture carries its own prototypes (the reference labels plus the family hooks it implements).
PROTOTYPES = abi.get('prototypes', PROTOTYPES)
by_slot = {slot: name for name, slot in abi['methods'].items()}
PURE_TARGET = int(abi['pure_target'], 16) if 'pure_target' in abi else slots[214][0]
pure = {i for i, (t, _) in enumerate(slots) if t == PURE_TARGET}
renames = []
for base, (name, suffix) in abi['names'].items():
    mangled = f'_ZN25IOMobileFramebufferLegacy{len(name)}{name}{suffix}'
    slot = abi['methods'].get(base) or int(base[len('opaque'):])
    require(discriminator(mangled) == slots[slot][1], f'Reviewed name {name} has the diversity of slot {slot}')
    renames.append(f'#define {base} {name}\n')
leaves = ' '.join(f'LEAF({i})' for i in abi['leaves'])
# The macOS family's swap request and notification fields (gen-board-abi.py); the iPadOS header has none of them.
MACOS_CONSTANTS = ('#define NATIVE_LEGACY_MACOS 1\n'
    f"static constexpr unsigned kLegacyCurrentSwap={D['current']};\n"
    f"static constexpr unsigned kRequestDropReasons={R.get('drop_reasons', 0)},kRequestSwapInfoA={R.get('swap_info_a', 0)},kRequestSwapInfoB={R.get('swap_info_b', 0)};\n"
    f"static constexpr unsigned kLegacySwapInfoTime={D.get('swap_info_time', 0)},kLegacySwapInfoHeld={D.get('swap_info_held', 0)};\n"
    f"static constexpr unsigned kNotifyAsyncReference={N.get('async_reference', 0)},kNotifyMask={N.get('mask', 0)},kNotifyLastTime={N.get('last_time', 0)};\n"
    ) if MACOS else ''
header = f'''// SPDX-License-Identifier: BSD-2-Clause-Patent
// Opaque ABI storage for the original iPadOS 27 (24A446) class, generated from {ABI_PATH.name}. Each original slot is declared
// under a name whose pointer-authentication discriminator is the original slot's diversity (the names below), so original
// callers authenticate the owned subclass's entries. Only qualified base prototypes may be called from source.
#pragma once
#include <IOKit/IOService.h>
#include <libkern/libkern.h>
extern "C" OSObject *native_legacy_default_surface_create(OSObject *,uint32_t,uint32_t);
struct OriginalLegacySwapRequest;
struct OriginalLegacyStateRequest {{uint32_t skipRequested,requested,skipPowered,powered;uint8_t changed;uint8_t pad[11];}};
static constexpr unsigned kLegacyVsyncClients={D['vsync_clients']};
static constexpr unsigned kRequestRect0={R['rect0']},kRequestRect1={R['rect1']},kRequestMasks={R['masks']},kRequestOptions={R['options']},kRequestDims={R['dims']},kRequestSurfaces={R['surfaces']},kRequestNext={R['next']};
#define NATIVE_LEGACY_LEAVES(LEAF) {leaves}
#define NATIVE_LEGACY_DEFAULT_SURFACE 1
#define NATIVE_LEGACY_CANCEL_SWAPS 1
{MACOS_CONSTANTS}static constexpr unsigned kLegacyDefaultSurface={D['default_surface']};
{''.join(renames)}class IOMobileFramebufferLegacy : public IOService {{
 OSDeclareAbstractStructors(IOMobileFramebufferLegacy)
 unsigned char originalPrivate[{abi['instance_size']}-sizeof(IOService)];
public:
 bool installDefaultSurface(uint32_t width,uint32_t height) {{
  auto self=reinterpret_cast<unsigned char *>(this);
  OSObject *root=nullptr,*surface=nullptr;
  memcpy(&surface,self+kLegacyDefaultSurface,sizeof(surface));
  if(surface)return true;
  memcpy(&root,self+{D['surface_root']},sizeof(root));
  if(!root)return false;
  surface=native_legacy_default_surface_create(root,width,height);
  if(!surface)return false;
  // Transfer the factory reference to the family; its stop path releases this field.
  memcpy(self+kLegacyDefaultSurface,&surface,sizeof(surface));
  return true;
 }}
 void installBootDimensions(uint32_t width,uint32_t height) {{
  memcpy(reinterpret_cast<unsigned char *>(this)+{D['width']},&width,4);memcpy(reinterpret_cast<unsigned char *>(this)+{D['height']},&height,4);
 }}
 const OriginalLegacySwapRequest *pendingSwapRequest() const {{
  const OriginalLegacySwapRequest *request=nullptr;
  memcpy(&request,reinterpret_cast<const unsigned char *>(this)+{D['head']},sizeof(request));return request;
 }}
 const OriginalLegacySwapRequest *queuedAfter(const OriginalLegacySwapRequest *request) const {{
  if(!request)return nullptr;
  const OriginalLegacySwapRequest *next=nullptr;
  memcpy(&next,reinterpret_cast<const unsigned char *>(request)+kRequestNext,sizeof(next));return next;
 }}
 // Tail queue: head {D['head']}, tail pointer {D['tail']}, each request's next {R['next']} and previous-link {R['prev']}; the head moves
 // to the current-swap slot {D['current']} for the original completion body.
 bool activateOnlyPendingSwap(const OriginalLegacySwapRequest *request) {{
  auto self=reinterpret_cast<unsigned char *>(this);
  auto bytes=reinterpret_cast<const unsigned char *>(request);
  const void *current=nullptr,*head=nullptr,*tail=nullptr,*next=nullptr,*previous=nullptr;
  memcpy(&current,self+{D['current']},8);memcpy(&head,self+{D['head']},8);memcpy(&tail,self+{D['tail']},8);
  if(!request || current || head!=request)return false;
  memcpy(&next,bytes+{R['next']},8);memcpy(&previous,bytes+{R['prev']},8);
  if(previous!=self+{D['head']})return false;
  if(next) {{
   const void *link=self+{D['head']};
   memcpy(const_cast<unsigned char *>(reinterpret_cast<const unsigned char *>(next))+{R['prev']},&link,8);
  }} else if(tail!=bytes+{R['next']})return false;
  memcpy(self+{D['current']},&request,8);
  if(next) {{memcpy(self+{D['head']},&next,8);}}
  else {{const void *empty=nullptr,*emptyTail=self+{D['head']};memcpy(self+{D['head']},&empty,8);memcpy(self+{D['tail']},&emptyTail,8);}}
  return true;
 }}
 void free() override;
 bool init(OSDictionary *properties=nullptr) override;
 IOReturn setProperties(OSObject *) override;
 void systemWillShutdown(IOOptionBits) override;
 IOService *probe(IOService *,SInt32 *) override;
 bool start(IOService *) override;
 void stop(IOService *) override;
 IOWorkLoop *getWorkLoop() const override;
 IOReturn newUserClient(task_t,void *,UInt32,IOUserClient **) override;
 IOReturn setPowerState(unsigned long,IOService *) override;
'''
for i in range(BASE, len(slots)):
    if i in by_slot:
        header += f' virtual {PROTOTYPES[by_slot[i]]};\n'
    elif i in pure:
        header += f' virtual __attribute__((noreturn)) void opaque{i}()=0;\n'
    else:
        header += f' virtual __attribute__((deprecated("Unclassified ABI: never call from source"))) void opaque{i}();\n'
header += f'}};\nstatic_assert(sizeof(IOMobileFramebufferLegacy)=={abi["instance_size"]},"Actual original instance extent");\n'
(OUT / 'OriginalLegacyFramebufferABI.h').write_text(header)
print(run(['python3', ROOT / 'scripts/build-arm-driver.py', 'NativeLegacyDisplay'], text=True), end='')



def macho(data):
    """Load commands, segments and sections of an arm64e relocatable object."""
    magic, cpu, _, _, count = struct.unpack_from('<5I', data)
    require(magic == 0xfeedfacf and cpu == 0x100000c, 'arm64 Mach-O object')
    commands, segments, offset = [], [], 32
    for _ in range(count):
        command, size = struct.unpack_from('<2I', data, offset)
        commands.append((command, offset, size))
        if command == 0x19:
            nsects = struct.unpack_from('<I', data, offset + 64)[0]
            sections = []
            for i in range(nsects):
                at = offset + 72 + 80 * i
                va, length, fileoff = struct.unpack_from('<QQI', data, at + 32)
                sections.append({'name': data[at:at + 16].rstrip(b'\0').decode(), 'va': va, 'size': length,
                                 'fileoff': fileoff, 'command_offset': at})
            segments.append({'sections': sections})
        offset += size
    return {'commands': commands, 'segments': segments}


obj = OUT / 'NativeLegacyDisplay.o'
raw = obj.read_bytes()
image = macho(raw)
st = next(p for c, p, _ in image['commands'] if c == 2)
sy, count, strings, _ = struct.unpack_from('<4I', raw, st + 8)
symbols = []
for i in range(count):
    ix, kind, section, _, va = struct.unpack_from('<IBBHQ', raw, sy + i * 16)
    symbols.append((raw[strings + ix:raw.index(b'\0', strings + ix)].decode(), va, kind))
vtable = next(va for name, va, _ in symbols if name == '__ZTV19NativeLegacyDisplay')
entries = {}
for segment in image['segments']:
    for sec in segment['sections']:
        if sec['va'] <= vtable < sec['va'] + sec['size']:
            ro, rc = struct.unpack_from('<2I', raw, sec['command_offset'] + 56)
            for i in range(rc):
                offset, bits = struct.unpack_from('<2I', raw, ro + i * 8)
                # extern, 8 bytes, ARM64_RELOC_AUTHENTICATED_POINTER
                if bits >> 27 & 1 and bits >> 25 & 3 == 3 and bits >> 28 == 11:
                    word = struct.unpack_from('<Q', raw, sec['fileoff'] + offset)[0]
                    entries[sec['va'] + offset] = (symbols[bits & 0xffffff][0], word)
compiled = [entries.get(vtable + 16 + i * 8) for i in range(len(slots))]
require(all(compiled) and vtable + 16 + len(slots) * 8 not in entries, f'Exact owned {len(slots)}-entry vtable')
for i, (name, word) in enumerate(compiled):
    require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == slots[i][1],
            f'Slot {i} ({name}) signed with IA, address diversity and the original diversity {slots[i][1]:#x}')
family = range(*(int(x, 16) for x in abi['family_text'])) if 'family_text' in abi else range(0xfffffe000a27c000, 0xfffffe000a29a000)
bindings = {name: int(va, 16) + slide for name, va in abi['bindings'].items()}
owned, native = [], []
for i, (name, _) in enumerate(compiled):
    if name.startswith(('__ZN19NativeLegacyDisplay', '__ZNK19NativeLegacyDisplay')):
        owned.append(i)
    elif '25IOMobileFramebufferLegacy' in name:
        require(i not in pure, f'No unresolved original abstract target at slot {i}')
        require(bindings.get(name, slots[i][0] + slide) == slots[i][0] + slide, 'One original address per name')
        bindings[name] = slots[i][0] + slide
    else:
        require(i < BASE and slots[i][0] not in family, f'Slot {i} ({name}) is inherited unchanged by the original family')
        native.append(i)
require(pure <= set(owned), 'Every original abstract slot is implemented by the owned backend')
undefined = {n for n, _, k in symbols if k == 1 and 'IOMobileFramebufferLegacy' in n}
require(undefined <= set(bindings), 'Every original-class import is bound: ' + ', '.join(sorted(undefined - set(bindings))))

asm = OUT / 'original-bindings.S'
# Absolute symbols get no fixup: a pointer to one is neither signed nor moved. Every original function is therefore reached through
# an owned stub in kernel text (the vtable signs and moves it like any native code), whose branch lands on the original. Data
# symbols are reached through GOT entries, which keep their absolute value.
DATA = {'__ZN25IOMobileFramebufferLegacy10gMetaClassE', '__ZTV25IOMobileFramebufferLegacy'}
text, addresses = '.text\n.p2align 2\n', ''
for name, va in sorted(bindings.items()):
    target = f'{va:#x}'
    if name in DATA:
        # Reached through GOT entries: plain pointers that the emitter does not move.
        addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
    else:
        # The absolute target lives in the other object, so the branch stays a relocation the linker resolves.
        addresses += f'.globl {name}.original\n.set {name}.original, {target}\n'
        text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
asm.write_text(text)
(OUT / 'original-addresses.S').write_text(addresses)
sdk = run(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], text=True).strip()
run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', asm, '-o', OUT / 'original-bindings.o'])
run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', OUT / 'original-addresses.S', '-o', OUT / 'original-addresses.o'])
llvm = Path(run(['brew', '--prefix', 'llvm'], text=True).strip()) / 'bin'
late = OUT / 'NativeLegacyDisplay.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NativeLegacyDisplay.cpp', obj, late])

# The board probe and the owned support code, compiled with the kernel's own C++ flags.
r = json.loads((ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json').read_text().strip().rstrip(','))
source = ROOT / 'kits/wuji/LegacyDisplayProbe.cpp'


# wuji's drivers are compiled for size: the native __TEXT_EXEC has to end before the collection's __DATA (XnuPrelink's
# fileset_layout.py, "Native code would collide with collection data"), and with -O2 everywhere there is no room left. The GPU
# objects keep the kernel's -O2 (they are on the frame path).
def size_flag(dst):
    if Path(dst).parent.name == 'gpu':
        return ()
    return ('-Os',) if Path(dst).stem.startswith(('WifiNet', 'WujiWifi', 'WujiQcomDwc3', 'NativeHidInput')) else ('-Oz',)


def compile_cpp(src, dst, extra=()):
    cmd, args, i = [], r['arguments'], 0
    while i < len(args):
        value = args[i]
        if value == r['file']:
            cmd.append(str(src))
        elif value == '-o':
            cmd += ['-o', str(dst)]
            i += 1
        elif value in ('-MF', '-MT', '-MJ'):
            i += 1
        elif value == '-Xclang' and args[i + 1].startswith('-W'):
            i += 1
        elif not value.startswith('-W'):
            cmd.append(value)
        i += 1
    cmd += ['-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-unnecessary-virtual-specifier', '-Wno-c99-designator',
            '-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion', '-I', str(ROOT / '.cache/xnu-work/osfmk'), *size_flag(dst), *extra]
    run(cmd, cwd=r['directory'])


def compile_c(src, dst, recipe='osfmk/DEVELOPMENT/startup.o.json', extra=()):
    """A C board core with the flags of one kernel C file (osfmk for the cores, bsd for the VFS readers)."""
    rc = json.loads((ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837' / recipe).read_text().strip().rstrip(','))
    cmd, args, i = [], rc['arguments'], 0
    while i < len(args):
        value = args[i]
        if value == rc['file']:
            cmd.append(str(src))
        elif value in ('-o', '-MF', '-MT', '-MJ'):
            if value == '-o':
                cmd += ['-o', str(dst)]
            i += 1
        elif value == '-Xclang' and args[i + 1].startswith('-W'):
            i += 1
        elif not value.startswith('-W'):
            cmd.append(value)
        i += 1
    cmd += ['-Wall', '-Wextra', '-Werror', '-mgeneral-regs-only', '-I', str(ROOT / '.cache/xnu-work/osfmk'), '-I', str(ROOT / 'kits/wuji'),
            '-I', str(ROOT / 'kits/ArmSmmu4K'), *size_flag(dst), *extra]
    run(cmd, cwd=rc['directory'])


compile_cpp(source, OUT / 'LegacyDisplayProbe.o')
support = OUT / 'LegacyDisplaySupport27.cpp'
support.write_text('''// SPDX-License-Identifier: BSD-2-Clause-Patent
// Generated by build-gop-legacy-display-27.py. The iPadOS 27 IOSurface has no allocation-size getter: bound the copy by the
// surface's memory descriptor instead. Board probes not yet built for iPadOS 27 start nothing.
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
extern "C" IOMemoryDescriptor *native_legacy_surface_descriptor(OSObject *);
extern "C" OSObject *native_legacy_surface_create(OSObject *,void *,OSDictionary *);
extern "C" IOReturn native_legacy_surface_allocate(OSObject *);
extern "C" uint64_t native_legacy_surface_width(OSObject *),native_legacy_surface_height(OSObject *);
extern "C" uint64_t native_legacy_surface_stride(OSObject *);
extern "C" uint32_t native_legacy_surface_format(OSObject *),native_legacy_surface_planes(OSObject *);
extern "C" OSObject *native_legacy_default_surface_create(OSObject *root,uint32_t width,uint32_t height) {
    if(!root || !width || !height || width>16384 || height>16384)return nullptr;
    const uint64_t stride=(uint64_t(width)*4+127)&~uint64_t(127);
    const uint64_t bytes=(stride*height+4095)&~uint64_t(4095);
    OSDictionary *properties=OSDictionary::withCapacity(6);
    if(!properties)return nullptr;
    const char *keys[]={"IOSurfaceWidth","IOSurfaceHeight","IOSurfaceBytesPerRow",
                        "IOSurfaceBytesPerElement","IOSurfacePixelFormat","IOSurfaceAllocSize"};
    const uint64_t values[]={width,height,stride,4,0x42475241,bytes};
    bool valid=true;
    for(unsigned i=0;i<6 && valid;++i) {
        OSNumber *number=OSNumber::withNumber(values[i],64);
        valid=number && properties->setObject(keys[i],number);
        if(number)number->release();
    }
    OSObject *surface=valid?native_legacy_surface_create(root,nullptr,properties):nullptr;
    properties->release();
    if(!surface){printf("sheng-fb: default surface factory failed\\n");return nullptr;}
    IOReturn status=native_legacy_surface_allocate(surface);
    IOMemoryDescriptor *memory=native_legacy_surface_descriptor(surface);
    valid=status==kIOReturnSuccess && memory && memory->getLength()>=bytes &&
          native_legacy_surface_width(surface)==width && native_legacy_surface_height(surface)==height &&
          native_legacy_surface_stride(surface)==stride && native_legacy_surface_format(surface)==0x42475241 &&
          native_legacy_surface_planes(surface)==0;
    printf("sheng-fb: default surface %p status 0x%x valid %u %ux%u stride %llu bytes %llu\\n",
           surface,status,valid,width,height,stride,bytes);
    if(!valid){surface->release();return nullptr;}
    return surface;
}
extern "C" uint64_t native_legacy_surface_allocation(OSObject *surface) {
    IOMemoryDescriptor *memory=native_legacy_surface_descriptor(surface);return memory?memory->getLength():0;
}
// The board diagnostic page is not drawn on iPadOS 27: the keystore service's extension rows go nowhere.
extern "C" {char boot_progress_ext[8][48];}
// No boot progress animation runs on iPadOS 27: the scanout is always free and no pulse anchors to the framebuffer.
// wuji has no BootProgress, which on UniXNU-sheng owns the screen text and yields it here, so the kernel's -v console kept drawing
// over the lock screen. At the first scanout the video console stops drawing text (wuji_console_video_off, patch 0054); console
// output, the log ring and the console mirror go on. Not NativeLegacyDisplay's macOS handOffConsole (vc_progress_set(FALSE, 0),
// PE_initialize_console(kPEDisableScreen)): PE_initialize_console switches to the serial console, which wuji lacks, and the
// kPEDisableScreen pause (gc_pause) sets disableConsoleOutput, which returns from console_write before the mirror: apfs-22..30
// lost every log line from the first scanout on, and the boots that took it reset there. Setting the flag takes no lock, so the
// scanout path may do it directly. wuji-console-over-ui=1 keeps the old behaviour.
#include <pexpert/pexpert.h>
#include <IOKit/IOLib.h>
extern "C" volatile uint32_t wuji_console_video_off;   // osfmk/console/video_console.c (patch 0054)
volatile uint32_t wuji_console_handed_off;
extern "C" int boot_progress_prepare_scanout(void) {
    if(!__atomic_exchange_n(&wuji_console_handed_off,1U,__ATOMIC_ACQ_REL)) {
        unsigned keep=0;PE_parse_boot_argn("wuji-console-over-ui",&keep,sizeof(keep));
        if(keep==1) {wuji_console_handed_off=2;return 1;}
        IOLog("wuji: first scanout; kernel console text leaves the screen (logs continue)\\n");
        __atomic_store_n(&wuji_console_video_off,1U,__ATOMIC_RELEASE);
    }
    return 1;
}
extern "C" void boot_progress_cancel_scanout(void) {}
extern "C" void boot_progress_stage(const char *) {}
extern "C" int boot_progress_pulse_anchor(uintptr_t,uint64_t,unsigned,unsigned,unsigned) {return 0;}

// Stubs for optional GPU/DPU/trace weak_import hooks (arm64e ld64 requires concrete targets for signed auth_ptr slots)
extern "C" bool native_adreno_fences(uint32_t *, uint32_t *) { return false; }
extern "C" bool native_adreno_fences_detail(uint32_t *, uint32_t *, uint32_t *) { return false; }
extern "C" bool native_adreno_surface_fence(uint64_t, uint64_t, uint64_t, void *) { return false; }
extern "C" void native_adreno_register_display_wake(void (*)(void *), void *) {}
extern "C" void native_adreno_arm_display_watch(uint32_t, uint32_t, uint32_t, bool, uint64_t) {}
extern "C" void native_adreno_disarm_display_watch(void) {}
extern "C" int native_gpu_trace_enabled(void) { return 0; }
extern "C" void native_gpu_trace_record(uint32_t, uint32_t, const uint64_t *, uint32_t) {}
// Weak: UniXNU's ShengUfs (the source storage archive) defines the real ones; DPU scanout stays off on wuji.
extern "C" __attribute__((weak)) uint32_t native_ufs_dpu_map(unsigned, const uint64_t *, unsigned) { return 0; }
extern "C" __attribute__((weak)) volatile uint32_t native_ufs_dpu_state = 0;
// GopFramebuffer f39d82b weak imports wuji does not implement (arm64e ld64 needs a concrete target). Strong, as the stubs above: a
// weak definition with no strong one leaves a weak-def-coalesce chained import in the kernel, which XnuPrelink refuses.
extern "C" bool native_adreno_ring_done_lockfree(uint32_t *, uint32_t *) { return false; }
extern "C" void sheng_gpu_note_display_wait(void) {}
extern "C" const unsigned native_legacy_request_layout[6] = {
    17, 81, 984, 996, 1008, 2944
};
''')
compile_cpp(support, OUT / 'LegacyDisplaySupport27.o')
# The keystore state service (AppleKeyStoreState) and its probe, unchanged from iPadOS 17.
keystore_source = ROOT / 'kits/wuji/KeyStoreProbe.cpp'
compile_cpp(keystore_source, OUT / 'KeyStoreProbe.o')
print(run(['python3', ROOT / 'scripts/build-arm-driver.py', 'NativeKeyStoreEvents'], text=True), end='')
keyevents = ROOT / 'build/apple-key-store-state'
keyevents_late = keyevents / 'NativeKeyStoreEvents.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NativeKeyStoreEvents.cpp',
     keyevents / 'NativeKeyStoreEvents.o', keyevents_late])
print(run(['python3', ROOT / 'scripts/build-arm-driver.py', 'NativeGOPPresenter'], text=True), end='')
gop = ROOT / 'build/native-gop-presenter'
gop_late = gop / 'NativeGOPPresenter.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NativeGOPPresenter.cpp',
     gop / 'NativeGOPPresenter.o', gop_late])


def object_symbols(data):
    commands = macho(data)['commands']
    st = next(p for c, p, _ in commands if c == 2)
    sy, count, strings, _ = struct.unpack_from('<4I', data, st + 8)
    found = []
    for i in range(count):
        ix, kind, _, _, va = struct.unpack_from('<IBBHQ', data, sy + i * 16)
        found.append((data[strings + ix:data.index(b'\0', strings + ix)].decode(), va, kind))
    return found


def object_vtable(data, found, name, count):
    """[(symbol, signed word)] of the first count entries of vtable name (authenticated pointer relocations)."""
    va = next(v for n, v, _ in found if n == name)
    entries = {}
    for segment in macho(data)['segments']:
        for sec in segment['sections']:
            if sec['va'] <= va < sec['va'] + sec['size']:
                ro, rc = struct.unpack_from('<2I', data, sec['command_offset'] + 56)
                for i in range(rc):
                    offset, bits = struct.unpack_from('<2I', data, ro + i * 8)
                    if bits >> 27 & 1 and bits >> 25 & 3 == 3 and bits >> 28 == 11:
                        entries[sec['va'] + offset] = (found[bits & 0xffffff][0],
                                                       struct.unpack_from('<Q', data, sec['fileoff'] + offset)[0])
    return [entries.get(va + 16 + i * 8) for i in range(count)]


# The software AES-CBC provider (UniXNU drivers/SoftwareAES, NativeAES.cpp), an IOAESAccelerator of the original
# IOCryptoAcceleratorFamily, as UniXNU-sheng builds it for macOS. AppleImage4 matches the device tree's "defaults" node and its start
# waits for an IOAESAccelerator service without a limit (kmod_expert_finalize), holding its expert lock; wuji has no AES engine, so
# "defaults" never finished matching and IOKit never went quiet (the boot waited on that for about 240 s). Its vtable must be the
# collection's slot for slot (software-aes-24A446.json, written by gen-software-aes-24A446.py).
AES_OUT = OUT / 'software-aes'
AES_OUT.mkdir(parents=True, exist_ok=True)
aes_fixture = Path(__file__).resolve().with_name(f'software-aes-{BUILD}.json')
aes_abi = json.loads(aes_fixture.read_text())
require(aes_abi['kernelcache_sha256'] == abi['kernelcache_sha256'], 'AES fixture of the same collection')
require(int(aes_abi['instance_size'], 16) == 0x120, 'IOAESAccelerator instance size of OriginalAESABI.h')
require(aes_abi['base_slots'] == BASE, 'AES fixture IOService slot count')
aes_source = ROOT / 'drivers/SoftwareAES/NativeAES.cpp'
compile_cpp(aes_source, AES_OUT / 'NativeAES.o', ('-DNATIVE_AES_DARWIN26=1',))
aes_raw = (AES_OUT / 'NativeAES.o').read_bytes()
aes_found = object_symbols(aes_raw)
aes_slots = [(int(t, 16), int(d, 16)) for t, d in aes_abi['slots']]
aes_pure = int(aes_abi['pure_target'], 16)
aes_bindings = {n: int(v, 16) + slide for n, v in aes_abi['bindings'].items()}
aes_vt = '__ZTV9NativeAES'
aes_family = ('19IOCryptoAccelerator', '16IOAESAccelerator')
aes_entries = object_vtable(aes_raw, aes_found, aes_vt, len(aes_slots) + 1)
require(all(aes_entries[:len(aes_slots)]) and not aes_entries[len(aes_slots)], f'{aes_vt}: exactly the {len(aes_slots)} IOAESAccelerator entries')
aes_own = ('__ZN9NativeAES', '__ZNK9NativeAES')
for i, (name, word) in enumerate(aes_entries[:len(aes_slots)]):
    require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == aes_slots[i][1],
            f'{aes_vt} slot {i} ({name}) signed with the original diversity {aes_slots[i][1]:#x}')
    if name.startswith(aes_own):
        continue
    if any(c in name for c in aes_family):
        require(aes_slots[i][0] != aes_pure, f'{aes_vt} slot {i}: the abstract original slot is implemented')
        require(aes_bindings.setdefault(name, aes_slots[i][0] + slide) == aes_slots[i][0] + slide,
                f'{aes_vt} slot {i} ({name}) is the original entry')
    else:
        require(i < BASE, f'{aes_vt} slot {i} ({name}) is a kernel method within the IOService slots')
aes_used = {n for n, _, k in aes_found if k == 1 and any(c in n for c in aes_family)}
require(not (aes_used - set(aes_bindings)), f'AES imports bound to the collection: {sorted(aes_used - set(aes_bindings))}')
aes_used |= {e[0] for e in aes_entries[:len(aes_slots)] if not e[0].startswith(aes_own) and any(c in e[0] for c in aes_family)}
aes_text, aes_addresses = '.text\n.p2align 2\n', ''
for name in sorted(aes_used):
    va = aes_bindings[name]
    if name.endswith('10gMetaClassE') or name.startswith('__ZTV'):
        aes_addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
    else:
        aes_addresses += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
        aes_text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
(AES_OUT / 'aes-bindings.S').write_text(aes_text)
(AES_OUT / 'aes-addresses.S').write_text(aes_addresses)
for stem in ('aes-bindings', 'aes-addresses'):
    run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', AES_OUT / (stem + '.S'), '-o', AES_OUT / (stem + '.o')])
aes_late = AES_OUT / 'NativeAES.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NativeAES.cpp',
     AES_OUT / 'NativeAES.o', aes_late])
aes_probe = ROOT / 'kits/wuji/SoftwareAesProbe.cpp'
compile_cpp(aes_probe, AES_OUT / 'SoftwareAesProbe.o')
aes_objects = [aes_late, AES_OUT / 'aes-bindings.o', AES_OUT / 'aes-addresses.o', AES_OUT / 'SoftwareAesProbe.o']
print(f'AES: {len(aes_used)} original bindings, {aes_vt} matches the original {len(aes_slots)} diversities')

# Buttons and their HID device, as UniXNU-sheng's build-gop-legacy-display-27.py links them: NativeHidInput (ShengHidInput)
# compiled against the public IOHIDFamily headers, so every IOHIDDevice virtual keeps its real name and pointer-authentication
# discriminator, then bound to the original IOHIDDevice of this fileset (hid-device-24A446.json, UniXNU-sheng's, for the same
# kernelcache as legacy-display-24A446.json). build-wuji-hid-input.py compiles it and wuji's ButtonProbe.cpp; sheng's keyboard
# cover and touch are left out (wuji has neither).
print(run(['python3', ROOT / 'scripts/build-wuji-hid-input.py'], text=True), end='')
SRC = ROOT / 'build/wuji-hid-input'
hid_abi = json.loads(Path(__file__).resolve().with_name(f'hid-device-{BUILD}.json').read_text())
require(hid_abi['collection_slide'] == abi['collection_slide'], 'HID ABI of the same fileset as the legacy display ABI')
hid_slots = [(int(t, 16), int(d, 16)) for t, d in hid_abi['slots']]
hid_pure = {i for i, (t, _) in enumerate(hid_slots) if t == PURE_TARGET}
hid_bindings = {n: int(v, 16) + slide for n, v in hid_abi['bindings'].items()}
by_diversity = {}
for i, (_, d) in enumerate(hid_slots):
    by_diversity.setdefault(d, []).append(i)
hid_raw = (SRC / 'NativeHidInput.o').read_bytes()
hid_found = object_symbols(hid_raw)
hid_vtables = [n for n, _, k in hid_found if n.startswith('__ZTV') and k != 1 and '9MetaClassE' not in n]
# An original method in an owned vtable is bound to the original entry of that slot (a base-class override signs with the
# discriminator of the introducing IOService declaration, so its own name does not identify the slot); any other import by
# the slot whose discriminator its name has.
slot_of = {}
for vt_name in hid_vtables:
    for i, entry in enumerate(object_vtable(hid_raw, hid_found, vt_name, len(hid_slots))):
        if entry and '11IOHIDDevice' in entry[0]:
            require(slot_of.setdefault(entry[0], i) == i, f'{entry[0]}: one slot in every owned vtable')
for name in sorted({n for n, _, k in hid_found if k == 1 and ('11IOHIDDevice' in n)} - set(hid_bindings)):
    if name in slot_of:
        slot = slot_of[name]
    else:
        matches = by_diversity.get(discriminator(name[1:]), [])
        require(len(matches) == 1, f'{name}: one original IOHIDDevice slot with its discriminator')
        slot = matches[0]
    require(slot not in hid_pure, f'{name}: not an abstract original slot')
    hid_bindings[name] = hid_slots[slot][0] + slide
for vt_name in hid_vtables:
    entries = object_vtable(hid_raw, hid_found, vt_name, len(hid_slots))
    require(all(entries), f'{vt_name}: at least the {len(hid_slots)} IOHIDDevice entries')
    for i, (name, word) in enumerate(entries):
        require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == hid_slots[i][1],
                f'{vt_name} slot {i} ({name}) signed with the original diversity {hid_slots[i][1]:#x}')
        if '11IOHIDDevice' in name:
            require(hid_bindings.get(name) == hid_slots[i][0] + slide, f'{vt_name} slot {i} ({name}) is the original entry')
HID_DATA = {'__ZN11IOHIDDevice10gMetaClassE', '__ZTV11IOHIDDevice'}
hid_text, hid_addresses = '.text\n.p2align 2\n', ''
for name, va in sorted(hid_bindings.items()):
    if name in HID_DATA:
        hid_addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
    else:
        hid_addresses += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
        hid_text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
(OUT / 'hid-bindings.S').write_text(hid_text)
(OUT / 'hid-addresses.S').write_text(hid_addresses)
for stem in ('hid-bindings', 'hid-addresses'):
    run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', OUT / (stem + '.S'), '-o', OUT / (stem + '.o')])
hid_late = OUT / 'NativeHidInput.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NativeHidInput.cpp',
     SRC / 'NativeHidInput.o', hid_late])
hid_probe = ROOT / 'kits/wuji/HidInputProbe.cpp'
compile_cpp(hid_probe, OUT / 'HidInputProbe.o')
input_objects = [hid_late, OUT / 'hid-bindings.o', OUT / 'hid-addresses.o', OUT / 'HidInputProbe.o', SRC / 'ButtonProbe.o', SRC / 'TouchProbe.o']
print(f'HID: {len(hid_bindings)} original IOHIDDevice bindings, vtables {hid_vtables} match the original diversities')

# Adreno 840 (kits/wuji/WujiGpu.c: UniXNU-pudding's pudding_gpu.c, with the catalog ArmSmmu4K kit, kits/ArmSmmu4K 83969cd, as myron's
# build-native-legacy-display.py builds it; WujiGpuPerf.c attaches the GPU interrupt). The firmware is
# the tablet's own (/vendor/firmware/gen80200_{gmu.bin,sqe.fw,aqe.fw,zap.mbn}, pulled with adb into WUJI_GPU_FW); it is turned into
# a header here, in the build directory, and never enters the device repository. Without it the GPU objects are left out.
GPU_OUT = OUT / 'gpu'
GPU_OUT.mkdir(exist_ok=True)
gpu_fw = Path(os.environ.get('WUJI_GPU_FW', str(Path.home() / 'code/unixnu/captures/wuji-gpu/fw')))
gpu_names = {'gen80200_gmu.bin': 'pudding_gen80200_gmu_fw', 'gen80200_sqe.fw': 'pudding_adreno840_sqe_fw',
             'gen80200_aqe.fw': 'pudding_adreno840_aqe_fw', 'gen80200_zap.mbn': 'pudding_adreno840_zap_fw'}
gpu_objects = []
if all((gpu_fw / name).is_file() for name in gpu_names):
    text = '/* Generated by build-wuji-legacy-display-27.py from ' + str(gpu_fw) + '; proprietary, not for the repository. */\n'
    for name, symbol in gpu_names.items():
        blob = (gpu_fw / name).read_bytes()
        text += f'/* {name}: {len(blob)} bytes, sha256 {hashlib.sha256(blob).hexdigest()} */\n'
        text += f'static const unsigned char {symbol}[] __attribute__((aligned(8))) = {{' + ','.join(str(b) for b in blob) + '};\n'
        if symbol == 'pudding_gen80200_gmu_fw':
            text += f'static const unsigned int {symbol}_size = {len(blob)}u;\n'
    (GPU_OUT / 'wuji_gpu_fw.h').write_text(text)
    gpu_flags = ('-I', str(GPU_OUT), '-Wno-unused-function', '-Wno-unused-parameter', '-Wno-sign-compare', '-Wno-missing-field-initializers')
    for path in [ROOT / 'kits/wuji' / s for s in ('WujiGpu.c', 'WujiGpuPerf.c', 'WujiGpuShim.c', 'QcomQmp.c')] + \
            sorted((ROOT / 'kits/ArmSmmu4K').glob('ArmSmmu4K*.c')):
        compile_c(path, GPU_OUT / (path.stem + '.o'), 'bsd/DEVELOPMENT/wuji_ufs.o.json', gpu_flags)
        gpu_objects.append(GPU_OUT / (path.stem + '.o'))
    # display120 (kits/wuji/WujiDpu.c + WujiDpuPresent.cpp, wuji-f bit 0x8): needs ArmSmmu4K and pandora_gpu_issued/wait from WujiGpu.c.
    compile_c(ROOT / 'kits/wuji/WujiDpu.c', GPU_OUT / 'WujiDpu.o', 'bsd/DEVELOPMENT/wuji_ufs.o.json', gpu_flags)
    gpu_objects.append(GPU_OUT / 'WujiDpu.o')
    compile_cpp(ROOT / 'kits/wuji/WujiDpuPresent.cpp', GPU_OUT / 'WujiDpuPresent.o')
    gpu_objects.append(GPU_OUT / 'WujiDpuPresent.o')
    # The NativeAdreno ABI v2 user client (kits/wuji/WujiAdrenoUserClient.cpp, from UniXNU-pudding's pudding_adreno_uc.cpp); it also
    # defines pandora_gpu_release_ref, which WujiGpu.c calls.
    compile_cpp(ROOT / 'kits/wuji/WujiAdrenoUserClient.cpp', GPU_OUT / 'WujiAdrenoUserClient.o')
    gpu_objects.append(GPU_OUT / 'WujiAdrenoUserClient.o')
    # UniXNU's staged AGXAccelerator as build-adreno740-accelerator.py leaves it (an earlier archive step; drivers/Adreno740 is in the
    # tree when board.toml selects the Adreno740 component), and its publication (kits/wuji/WujiAdrenoPublish.cpp, wuji-gpu-metal=1).
    # Only objects built from the current source are taken.
    accel = ROOT / 'build/adreno740-accelerator'
    accel_source = ROOT / 'drivers/Adreno740/NativeAdrenoAccelerator.cpp'
    accel_objects = [accel / name for name in ('NativeAdrenoAccelerator.late.o', 'original-bindings.o', 'original-addresses.o')]
    accel_report = accel / 'build-report.json'
    if (accel_source.is_file() and accel_report.is_file() and all(p.is_file() for p in accel_objects) and
            json.loads(accel_report.read_text())['source_sha256'].get('drivers/Adreno740/NativeAdrenoAccelerator.cpp') == sha(accel_source)):
        compile_cpp(ROOT / 'kits/wuji/WujiAdrenoPublish.cpp', GPU_OUT / 'WujiAdrenoPublish.o')
        gpu_objects += [GPU_OUT / 'WujiAdrenoPublish.o', *accel_objects]
        print('GPU: staged AGXAccelerator and its publication linked')
    else:
        print('GPU: no staged AGXAccelerator (build-adreno740-accelerator.py); Metal discovery is left out')
    print(f'GPU: {len(gpu_objects)} objects, firmware from {gpu_fw}')
else:
    print(f'GPU: firmware not found in {gpu_fw}; the Adreno driver is left out')
input_objects += gpu_objects

# Panel brightness (kits/wuji/WujiBacklight.cpp): DCS 0x51 on DSI0 as UniXNU-pudding's pudding_dsi_send_bl, published to CoreBrightness
# as UniXNU-sheng's AppleARMBacklight.cpp. Its metaclass registers through the kernel's own initializers, as the user client's does.
compile_cpp(ROOT / 'kits/wuji/WujiBacklight.cpp', OUT / 'WujiBacklight.o')
input_objects.append(OUT / 'WujiBacklight.o')
# The battery (kits/wuji/WujiSoccp.cpp, WujiBattery.cpp): the SOCCP's battery manager over PMIC GLINK, attached as UniXNU-data-a-live's
# pandora_adsp.c does, with UniXNU-sheng's SMEM, SMP2P, GLINK and battery manager code. wuji-battery=1 surveys, 2 publishes.
for stem in ('QcomSmem', 'QcomSmp2p', 'QcomGlink', 'ShengBattmgr'):
    compile_c(ROOT / 'kits/wuji' / (stem + '.c'), OUT / (stem + '.o'))
    input_objects.append(OUT / (stem + '.o'))
for stem in ('WujiSoccp', 'WujiBattery'):
    compile_cpp(ROOT / 'kits/wuji' / (stem + '.cpp'), OUT / (stem + '.o'))
    input_objects.append(OUT / (stem + '.o'))
# The apps RSC DRV 2 owner (kits/wuji/Sm8850Platform/Sm8850Rpmh.c: one lock for every RPMh voter, TouchProbe.cpp, WujiWifi.c,
# WujiBt.cpp through WujiWcnPower.c, WujiSoccpStart.c, WujiAudioPas.c) over UniXNU-sheng's QcomRpmh.c (639d6a0, byte-identical),
# and the WCN7860 supply owner both radios share (kits/wuji/WujiWcnPower.c, sheng WcnPower.h shape).
for rel in ('QcomRpmh.c', 'Sm8850Platform/Sm8850Rpmh.c', 'WujiWcnPower.c'):
    compile_c(ROOT / 'kits/wuji' / rel, OUT / (Path(rel).stem + '.o'))
    input_objects.append(OUT / (Path(rel).stem + '.o'))
# Loading and starting the SOCCP (wuji-battery=3), with the bsd recipe for its firmware file reads.
compile_c(ROOT / 'kits/wuji/WujiSoccpStart.c', OUT / 'WujiSoccpStart.o', 'bsd/DEVELOPMENT/wuji_ufs.o.json')
input_objects.append(OUT / 'WujiSoccpStart.o')
# wuji audio (kits/wuji/WujiAudio*.{c,cpp}, wuji-f bit 0x4): ADSP PAS start + GLINK/GPR (QcomSmem/QcomSmp2p/QcomGlink/QcomQmp objects
# already linked above), AW882xx amps over GPI I2C.
for stem in ('WujiAudioPas', 'WujiAudioI2c', 'WujiAudioAmp'):
    compile_c(ROOT / f'kits/wuji/{stem}.c', OUT / f'{stem}.o', 'bsd/DEVELOPMENT/wuji_ufs.o.json')
    input_objects.append(OUT / f'{stem}.o')
# AW882xx amp bus: QUP1 SE4 in FIFO mode through UniXNU-sheng's GeniI2c.c (639d6a0, byte-identical)
compile_c(ROOT / 'kits/wuji/GeniI2c.c', OUT / 'GeniI2c.o')
input_objects.append(OUT / 'GeniI2c.o')
compile_c(ROOT / 'kits/wuji/WujiAudioReach.c', OUT / 'WujiAudioReach.o')
input_objects.append(OUT / 'WujiAudioReach.o')
compile_cpp(ROOT / 'kits/wuji/WujiAudio.cpp', OUT / 'WujiAudio.o')
input_objects.append(OUT / 'WujiAudio.o')
# wuji sensors (kits/wuji/WujiSensors*.c, wuji-f 0x40): SEE client over the ADSP IPC router (needs the ADSP; a status line until then).
compile_c(ROOT / 'kits/wuji/WujiSensorsCore.c', OUT / 'WujiSensorsCore.o')
compile_c(ROOT / 'kits/wuji/QcomQrtr.c', OUT / 'QcomQrtr.o')
compile_c(ROOT / 'kits/wuji/WujiQrtr.c', OUT / 'WujiQrtr.o')
compile_c(ROOT / 'kits/wuji/WujiFastrpcFiles.c', OUT / 'WujiFastrpcFiles.o')
compile_c(ROOT / 'kits/wuji/WujiFastrpc.c', OUT / 'WujiFastrpc.o')
compile_c(ROOT / 'kits/wuji/WujiSensors.c', OUT / 'WujiSensors.o')
input_objects += [OUT / 'WujiSensorsCore.o', OUT / 'WujiSensors.o', OUT / 'QcomQrtr.o', OUT / 'WujiQrtr.o', OUT / 'WujiFastrpcFiles.o', OUT / 'WujiFastrpc.o']
# Read-only census for the home indicator / Dock folder crash (kits/wuji/WujiUiProbe.c, wuji-f 0x8000).
compile_c(ROOT / 'kits/wuji/WujiUiProbe.c', OUT / 'WujiUiProbe.o', 'bsd/DEVELOPMENT/wuji_ufs.o.json')
input_objects.append(OUT / 'WujiUiProbe.o')
# Bluetooth (wuji-f 0x80): UniXNU/QcaBluetooth's qbt core and UART.SK transport (+ patches/QcaBluetooth) over WujiBt.cpp's polled UART,
# the SE5 clock from kits/wuji/Sm8850Platform (UniXNU's Sm8550GeniUart.c for wrapper 3 SE5), Peach firmware via QcaBtFirmware.c.
# The QcaBluetooth checkout, in sheng's lookup order: QCA_BLUETOOTH_DIR (e.g. QCA_BLUETOOTH_DIR=~/code/unixnu/refs/QcaBluetooth on the
# build command line), else the tree's drivers/QcaBluetooth, else the device repository's drivers/QcaBluetooth (a submodule of
# https://github.com/UniXNU/QcaBluetooth at the components.toml pin a474093, not added yet: set the variable until it is).
WUJI_DEVICE = (ROOT / 'kits/wuji').resolve().parent   # kits/wuji links the device repository's package/
BLUETOOTH = Path(os.environ.get('QCA_BLUETOOTH_DIR') or
                 (ROOT / 'drivers/QcaBluetooth' if (ROOT / 'drivers/QcaBluetooth').is_dir() else WUJI_DEVICE / 'drivers/QcaBluetooth'))
require((BLUETOOTH / 'include/qbt.h').exists(), 'QcaBluetooth module directory')
BT_OUT = OUT / 'qca-bluetooth'
bt_src = BT_OUT / 'src'
if bt_src.exists():
    shutil.rmtree(bt_src)
shutil.copytree(BLUETOOTH, bt_src, ignore=shutil.ignore_patterns('.git'))
for patch in sorted((WUJI_DEVICE / 'patches/QcaBluetooth').glob('*.patch')):
    run(['patch', '-p1', '--forward', '--quiet', '-i', patch], cwd=bt_src)
run([sys.executable, bt_src / 'tools/prepare-linux.py'])   # byte-identical btqca.c/.h, SHA-256 checked, into bt_src/out/linux


def data_const_strings(obj):
    """Move a locked third-party object's __TEXT,__cstring/__const to __DATA_CONST (btqca.c cannot wrap its literals)."""
    b = bytearray(Path(obj).read_bytes())
    magic, _, _, filetype, ncmds = struct.unpack_from('<IiiII', b, 0)
    require(magic == 0xfeedfacf and filetype == 1, f'{obj}: not a 64-bit MH_OBJECT')
    off = 32
    for _ in range(ncmds):
        cmd, size = struct.unpack_from('<II', b, off)
        if cmd == 0x19:
            for i in range(struct.unpack_from('<I', b, off + 64)[0]):
                s = off + 72 + 80 * i
                if b[s + 16:s + 32].rstrip(b'\0') == b'__TEXT' and b[s:s + 16].rstrip(b'\0') in (b'__cstring', b'__const'):
                    b[s + 16:s + 32] = b'__DATA_CONST'.ljust(16, b'\0')
        off += size
    Path(obj).write_bytes(b)


qbt_flags = ['-I', str(bt_src / 'include'), '-I', str(bt_src / 'src'), '-I', str(bt_src / 'shim'), '-I', str(bt_src / 'out/linux'),
             '-Wno-sign-compare', '-Wno-unused-parameter', '-Wno-shadow']
# src/qbt_transport.c is the iPadOS front end sheng's build-qca-bluetooth.py selects (UART.SK kernel control and pipe,
# kern.qbt_boot / kern.qbt_power_on): WujiBt.cpp serves bluetoothd through it. qbt_geni.c stays out (WujiBt.cpp polls the FIFO).
# It needs the bsd flags (skywalk, kern_control); its literals move to __DATA_CONST like the others, and its 16 KiB of FIFOs are
# __DATA,__data (the native __DATA had 96 KiB of room before it: scratchpad sw-bt.md).
for src in ('src/qbt_core.c', 'src/qbt_linux.c', 'src/qbt_transport.c', 'out/linux/btqca.c'):
    obj = BT_OUT / (Path(src).stem + '.o')
    compile_c(bt_src / src, obj, 'bsd/DEVELOPMENT/wuji_ufs.o.json', qbt_flags)
    data_const_strings(obj)
    input_objects.append(obj)
for stem in ('Sm8850GeniUart', 'Sm8850Gcc'):
    compile_c(ROOT / f'kits/wuji/Sm8850Platform/{stem}.c', OUT / f'{stem}.o')
    input_objects.append(OUT / f'{stem}.o')
compile_c(ROOT / 'kits/wuji/WujiBtCore.c', OUT / 'WujiBtCore.o')
compile_c(ROOT / 'kits/wuji/QcaBtFirmware.c', OUT / 'QcaBtFirmware.o', 'bsd/DEVELOPMENT/wuji_ufs.o.json')
compile_cpp(ROOT / 'kits/wuji/WujiBt.cpp', OUT / 'WujiBt.o', ['-I', str(bt_src / 'include')])
input_objects += [OUT / 'WujiBtCore.o', OUT / 'QcaBtFirmware.o', OUT / 'WujiBt.o']
# UniXNU-sheng's touch core (NvtTouchCore.c) on the GT9976N grid: TouchProbe.cpp's fingers.
compile_c(ROOT / 'kits/wuji/WujiTouchCore.c', OUT / 'WujiTouchCore.o')
input_objects.append(OUT / 'WujiTouchCore.o')
# Wi-Fi the official way (UniXNU docs/zh/porting/network.md; UniXNU-sheng build-gop-legacy-display-27.py:524-546,569-570): the
# Ath12kWifi component (board.toml [components], pinned 1846d2d in feeds.toml) with wuji's patches (patches/Ath12kWifi: WCN7860 Peach
# v2 17cb:110e), the board's nw_abi callbacks (kits/wuji/WujiWifiProbe.cpp, sheng WifiProbe.cpp's shape) over the PCIe0/SMMU hardware
# layer (kits/wuji/WujiWifi.c, bsd recipe), and sheng's WifiNet.cpp verbatim, whose classes register late (WujiWifiProbe.cpp runs its
# initializer). wuji-f 0x2 survey/link, 0x2|0x20000 the stack. WifiFirmware.c is built by the source-storage recipe, not here.
# ArmSmmu4K comes with the GPU objects, else it is built below.
DEVICE = Path(os.environ.get('UNIXNU_DEVICE') or ROOT)
WIFI = Path(os.environ.get('ATH12K_WIFI_DIR') or
            (ROOT / 'drivers/Ath12kWifi' if (ROOT / 'drivers/Ath12kWifi').is_dir() else DEVICE / 'drivers/Ath12kWifi'))
require((WIFI / 'include/nw_abi.h').exists(), 'Ath12kWifi module directory (board.toml [components] Ath12kWifi)')
WIFI_PATCHES = next((p for p in (ROOT / 'patches/Ath12kWifi', (ROOT / 'kits/wuji').resolve().parent / 'patches/Ath12kWifi')
                     if (p / 'series').is_file()), None)
require(WIFI_PATCHES, 'patches/Ath12kWifi (WCN7860 support)')
compile_c(ROOT / 'kits/wuji/WujiWifi.c', OUT / 'WujiWifi.o', 'bsd/DEVELOPMENT/wuji_ufs.o.json')
compile_cpp(ROOT / 'kits/wuji/WujiWifiProbe.cpp', OUT / 'WujiWifiProbe.o', ('-I', str(WIFI / 'include'), '-I', str(ROOT / 'kits/wuji')))
compile_cpp(ROOT / 'kits/wuji/WifiNet.cpp', OUT / 'WifiNet.o', ('-I', str(WIFI / 'include')))
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_WifiNet.cpp',
     OUT / 'WifiNet.o', OUT / 'WifiNet.late.o'])
# The component's first build fetches nothing new (deps are locked) but prepares and compiles 128 sources: no 300 s limit here.
wifi_objects = [Path(line.split(' ', 1)[1]) for line in subprocess.check_output(
    ['python3', str(ROOT / 'scripts/build-ath12k-wifi.py'), str(WIFI), str(OUT / 'ath12k-wifi'), '--patches', str(WIFI_PATCHES)],
    text=True).splitlines() if line.startswith('OBJ ')]
require(len(wifi_objects) > 100, 'Ath12kWifi objects')
input_objects += [OUT / 'WujiWifi.o', OUT / 'WujiWifiProbe.o', OUT / 'WifiNet.late.o', *wifi_objects]
# The audio service iOS's audio server plug-in opens (UniXNU-sheng 639d6a0 package/ShengAudioService.cpp verbatim, interface
# ShengAudioAbi.h; the plug-in is sheng's hal/ShengAudioPlugIn.c in the addon). Its classes register late, as WifiNet.cpp's:
# kits/wuji/WujiAudio.cpp publishService runs the initializer taken out of __mod_init_func. Its literals (class and property names)
# move to __DATA_CONST like btqca.o's: the kernel's __TEXT has to fit a hole of the original __PRELINK_TEXT.
compile_cpp(ROOT / 'kits/wuji/ShengAudioService.cpp', OUT / 'ShengAudioService.o')
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_ShengAudioService.cpp',
     OUT / 'ShengAudioService.o', OUT / 'ShengAudioService.late.o'])
data_const_strings(OUT / 'ShengAudioService.late.o')
input_objects.append(OUT / 'ShengAudioService.late.o')
# The thermal pressure level for iPadOS's thermalmonitord (kits/wuji/WujiThermalLevel.cpp, wuji-f 0x800000; UniXNU-sheng 639d6a0
# package/ThermalLevel.cpp with wuji's inputs and iOS units). Its classes register late, as sheng's do: wuji_thermal_level_publish
# runs the initializer taken out of __mod_init_func, and its literals move to __DATA_CONST like ShengAudioService's.
compile_cpp(ROOT / 'kits/wuji/WujiThermalLevel.cpp', OUT / 'WujiThermalLevel.o')
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_WujiThermalLevel.cpp',
     OUT / 'WujiThermalLevel.o', OUT / 'WujiThermalLevel.late.o'])
data_const_strings(OUT / 'WujiThermalLevel.late.o')
input_objects.append(OUT / 'WujiThermalLevel.late.o')
if not gpu_objects:
    for p in sorted((ROOT / 'kits/ArmSmmu4K').glob('ArmSmmu4K*.c')):
        compile_c(p, OUT / (p.stem + '.o'), 'bsd/DEVELOPMENT/wuji_ufs.o.json',
                  ('-Wno-unused-function', '-Wno-unused-parameter', '-Wno-sign-compare', '-Wno-missing-field-initializers'))
        input_objects.append(OUT / (p.stem + '.o'))

# Hardware video decode (kits/wuji/WujiVideo.cpp, boot argument wuji-video): UniXNU-sheng's QcomIris component (639d6a0, drivers/QcomIris,
# its own licences) with wuji's VPU 4 patch, sheng's build-gop-legacy-display-27.py shape: the iris core's C parts, the decoder device
# and VideoToolbox's paravirtualized codec host, whose classes register late (vt_paravirt_attach runs the initializer).
IRIS_SOURCE = Path(os.environ.get('QCOM_IRIS_DIR') or WUJI_DEVICE / 'drivers/QcomIris')
require((IRIS_SOURCE / 'kernel/VtParavirt.cpp').exists(), 'QcomIris module directory')
IRIS_OUT = OUT / 'qcom-iris'
IRIS = IRIS_OUT / 'src'
IRIS_OUT.mkdir(exist_ok=True)
iris_deps = IRIS_OUT / 'linux-cache'
if (IRIS / 'deps').exists():
    shutil.rmtree(iris_deps, ignore_errors=True)
    shutil.move(IRIS / 'deps', iris_deps)
shutil.rmtree(IRIS, ignore_errors=True)
shutil.copytree(IRIS_SOURCE, IRIS, ignore=shutil.ignore_patterns('.git', 'deps'))
if iris_deps.exists():
    shutil.move(iris_deps, IRIS / 'deps')
for patch in (WUJI_DEVICE / 'patches/QcomIris/series').read_text().split():
    run(['patch', '-p1', '--forward', '--quiet', '-i', WUJI_DEVICE / 'patches/QcomIris' / patch], cwd=IRIS)
input_objects += [Path(line.split(' ', 1)[1]) for line in run([sys.executable, ROOT / 'scripts/build-qcom-iris.py', IRIS, IRIS_OUT / 'c',
                                                              '--tree', ROOT], text=True).splitlines() if line.startswith('OBJ ')]
compile_c(ROOT / 'kits/wuji/Sm8850Platform/Sm8850VideoCc.c', IRIS_OUT / 'Sm8850VideoCc.o')
compile_c(ROOT / 'kits/wuji/QcomMdt.c', IRIS_OUT / 'QcomMdt.o')
iris_flags = ('-I', str(IRIS / 'include'), '-I', str(IRIS / 'kernel'), '-I', str(IRIS / 'shim'), '-I', str(ROOT / 'kits/wuji'),
              '-I', str(IRIS / 'deps/linux/drivers/media/platform/qcom/iris'), '-I', str(ROOT / 'kits/ArmSmmu4K'))
for src in (ROOT / 'kits/wuji/WujiVideo.cpp', IRIS / 'kernel/IrisMedia.cpp', IRIS / 'kernel/VtHost.cpp', IRIS / 'kernel/VtParavirt.cpp'):
    compile_cpp(src, IRIS_OUT / (src.stem + '.o'), iris_flags)
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_VtParavirt.cpp',
     IRIS_OUT / 'VtParavirt.o', IRIS_OUT / 'VtParavirt.late.o'])
for name in ('Sm8850VideoCc', 'QcomMdt', 'WujiVideo', 'IrisMedia', 'VtHost', 'VtParavirt.late'):
    data_const_strings(IRIS_OUT / (name + '.o'))
    input_objects.append(IRIS_OUT / (name + '.o'))
print('Video: the iris decoder device and the VideoToolbox host')

# The boot logo (kits/wuji/WujiBootLogo.c, drawn by patch 0057 with wuji-console-text=0): the IPSW's applelogo as UniXNU-data-a-live's
# tools/bootlogo.py writes it (PLOGO: width, height, ARGB over black), kept as one grey byte a pixel in a header in the build
# directory. It is Apple's: never in the repository. Without the file the header is empty and the panel is only cleared.
# The 84 KB pixel array lives in __DATA_CONST: the native __TEXT hole is full (USB device mode needed 552 bytes more).
logo_file = Path(os.environ.get('WUJI_BOOT_LOGO', str(Path.home() / 'code/unixnu/captures/wuji-logo/logo.bin')))
logo_text = '/* Generated by build-wuji-legacy-display-27.py; Apple\'s logo, not for the repository. */\n#include <stdint.h>\n'
if logo_file.is_file() and logo_file.read_bytes()[:8] == b'PLOGO\0\0\1':
    blob = logo_file.read_bytes()
    lw, lh = int.from_bytes(blob[8:12], 'little'), int.from_bytes(blob[12:16], 'little')
    grey = bytes(blob[16 + 4 * i] for i in range(lw * lh))   # B of B G R A: the logo is white, R = G = B
    logo_text += f'static const uint32_t wuji_boot_logo_w = {lw}u, wuji_boot_logo_h = {lh}u;\n'
    logo_text += 'static const uint8_t wuji_boot_logo_grey[] __attribute__((section("__DATA_CONST,__const"))) = {' + ','.join(str(b) for b in grey) + '};\n'
    print(f'boot logo: {lw}x{lh} from {logo_file}')
else:
    logo_text += 'static const uint32_t wuji_boot_logo_w = 0u, wuji_boot_logo_h = 0u;\nstatic const uint8_t wuji_boot_logo_grey[1] = {0};\n'
    print(f'boot logo: {logo_file} not found; the panel is only cleared')
(GPU_OUT / 'wuji_boot_logo.h').write_text(logo_text)
compile_c(ROOT / 'kits/wuji/WujiBootLogo.c', GPU_OUT / 'WujiBootLogo.o', 'bsd/DEVELOPMENT/wuji_ufs.o.json', ('-I', str(GPU_OUT)))
input_objects.append(GPU_OUT / 'WujiBootLogo.o')

# wuji USB serial console (kits/wuji/WujiUsb.cpp, wuji-f bit 0x1): the QcomXnuUsbDebug core of UniXNU-pudding/data-a-live over the DWC3.
for stem in ('WujiUsbDwc3', 'WujiUsbQualify', 'WujiUsbBypass', 'WujiUsbCdc'):
    compile_c(ROOT / 'kits/wuji' / (stem + '.c'), OUT / (stem + '.o'))
    input_objects.append(OUT / (stem + '.o'))
compile_cpp(ROOT / 'kits/wuji/WujiUsb.cpp', OUT / 'WujiUsb.o')
input_objects.append(OUT / 'WujiUsb.o')
# wuji USB device mode, milestone 2 (kits/wuji/WujiUsbXdci.cpp, WujiQcomDwc3.cpp; wuji-f bit 0x100): UniXNU-sheng's QcomDwc3Xdci, the
# native subclass of the original AppleUSBXDCI of this fileset, linked as sheng's build-gop-legacy-display-27.py l.574-623, 640-664,
# 696-712 link it, device half only (no AppleUSBXHCI). usb-xdci-24A446.json is sheng's, verbatim (same kernelcache).
usb_abi = json.loads(Path(__file__).resolve().with_name(f'usb-xdci-{BUILD}.json').read_text())
require(usb_abi['kernelcache_sha256'] == abi['kernelcache_sha256'], 'USB fixture of the same collection')
usb_slots = [(int(t, 16), int(d, 16)) for t, d in usb_abi['slots']]
usb_methods = {int(k): v for k, v in usb_abi['methods'].items()}
usb_pure = {i for i, (t, _) in enumerate(usb_slots) if t == PURE_TARGET}
USB_OUT = OUT / 'wuji-xdci'
USB_OUT.mkdir(parents=True, exist_ok=True)
usb_names = ({int(k): v for k, v in usb_abi['macros'].items()} if 'macros' in usb_abi else
             {179: 'XDCI_KEEP_CONFIGURATIONS', 227: 'XDCI_DESIRED_POWER', 267: 'XDCI_TRANSPORT_ACTIVE', 268: 'XDCI_POWER_ON',
              269: 'XDCI_POWER_OFF', 270: 'XDCI_PARAMETERS', 275: 'XDCI_CONTROLLER_RESET', 277: 'XDCI_PERIODIC_USAGE',
              278: 'XDCI_PERIODIC_SET'})
usb_header = '''// Generated from the reviewed AppleUSBXDCI fixture; opaque private storage only.
#pragma once
#include <IOKit/IOService.h>
'''
for slot, macro in usb_names.items():
    usb_header += f'#define {macro} {usb_methods[slot]["name"]}\n'
usb_header += f'''class AppleUSBXDCI : public IOService {{
 OSDeclareAbstractStructors(AppleUSBXDCI)
 unsigned char originalPrivate[{usb_abi['instance_size']}-sizeof(IOService)];
public:
 void free() override;
 bool init(OSDictionary *properties=nullptr) override;
 IOReturn setProperties(OSObject *) override;
 bool start(IOService *) override;
 void stop(IOService *) override;
 bool terminate(IOOptionBits options=0) override;
 IOWorkLoop *getWorkLoop() const override;
 IOReturn callPlatformFunction(const OSSymbol *,bool,void *,void *,void *,void *) override;
 IOReturn setPowerState(unsigned long,IOService *) override;
 unsigned long maxCapabilityForDomainState(IOPMPowerFlags) override;
 unsigned long initialPowerStateForDomainState(IOPMPowerFlags) override;
 IOReturn powerStateWillChangeTo(IOPMPowerFlags,unsigned long,IOService *) override;
 IOReturn powerStateDidChangeTo(IOPMPowerFlags,unsigned long,IOService *) override;
'''
for i in range(usb_abi.get('base_slots', 168), len(usb_slots)):
    m = usb_methods[i]
    suffix = '=0' if i in usb_pure else ''
    usb_header += f' virtual {m["returns"]} {m["name"]}({m["parameters"]}){suffix};\n'
usb_header += f'}};\nstatic_assert(sizeof(AppleUSBXDCI)=={usb_abi["instance_size"]},"Original controller instance size");\n'
(USB_OUT / 'OriginalUsbXdciABI.h').write_text(usb_header)
compile_cpp(ROOT / 'kits/wuji/WujiQcomDwc3.cpp', USB_OUT / 'WujiQcomDwc3.o', ('-I', str(USB_OUT)))
compile_cpp(ROOT / 'kits/wuji/WujiUsbXdci.cpp', USB_OUT / 'WujiUsbXdci.o')
usb_raw = (USB_OUT / 'WujiQcomDwc3.o').read_bytes()
usb_found = object_symbols(usb_raw)
usb_bindings = {n: int(v, 16) + slide for n, v in usb_abi['bindings'].items()}
usb_vt = '__ZTV12QcomDwc3Xdci'
usb_entries = object_vtable(usb_raw, usb_found, usb_vt, len(usb_slots))
require(all(usb_entries), f'{usb_vt}: at least the {len(usb_slots)} AppleUSBXDCI entries')
for i, (name, word) in enumerate(usb_entries):
    require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == usb_slots[i][1],
            f'{usb_vt} slot {i} ({name}) signed with the original diversity {usb_slots[i][1]:#x}')
    if '12AppleUSBXDCI' in name:
        require(i not in usb_pure, f'{usb_vt} slot {i} ({name}) implements an abstract original slot')
        require(usb_bindings.setdefault(name, usb_slots[i][0] + slide) == usb_slots[i][0] + slide, f'{name}: one original address')
    elif not name.startswith(('__ZN12QcomDwc3Xdci', '__ZNK12QcomDwc3Xdci')):
        require(i < usb_abi.get('base_slots', 168), f'{usb_vt} slot {i} ({name}) is inherited from IOService')
usb_slot_by_diversity = {d: i for i, (_, d) in enumerate(usb_slots)}
for name in sorted({n for n, _, k in usb_found if k == 1 and '12AppleUSBXDCI' in n} - set(usb_bindings)):
    slot = usb_slot_by_diversity.get(discriminator(name[1:]))
    require(slot is not None and slot not in usb_pure, f'{name}: an original concrete AppleUSBXDCI slot')
    usb_bindings[name] = usb_slots[slot][0] + slide
USB_DATA = {'__ZN12AppleUSBXDCI10gMetaClassE', '__ZTV12AppleUSBXDCI'}
usb_text, usb_addresses = '.text\n.p2align 2\n', ''
for name, va in sorted(usb_bindings.items()):
    if name in USB_DATA:
        usb_addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
    else:
        usb_addresses += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
        usb_text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
(USB_OUT / 'usb-bindings.S').write_text(usb_text)
(USB_OUT / 'usb-addresses.S').write_text(usb_addresses)
for stem in ('usb-bindings', 'usb-addresses'):
    run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', USB_OUT / (stem + '.S'), '-o', USB_OUT / (stem + '.o')])
usb_late = USB_OUT / 'WujiQcomDwc3.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_WujiQcomDwc3.cpp',
     USB_OUT / 'WujiQcomDwc3.o', usb_late])
input_objects += [usb_late, USB_OUT / 'usb-bindings.o', USB_OUT / 'usb-addresses.o', USB_OUT / 'WujiUsbXdci.o']
print(f'USB device: {len(usb_bindings)} original AppleUSBXDCI bindings, {usb_vt} matches the original diversities')
# Panel standby (kits/wuji/WujiDisplayStandby.cpp, disp-standby=1/2): GopFramebuffer's display power hooks, as UniXNU-sheng PR #183.
compile_cpp(ROOT / 'kits/wuji/WujiDisplayStandby.cpp', OUT / 'WujiDisplayStandby.o')
input_objects.append(OUT / 'WujiDisplayStandby.o')
archive = OUT / 'libNativeLegacyDisplay.late.a'
archive.unlink(missing_ok=True)
run(['xcrun', 'ar', 'rcs', archive, late, OUT / 'original-bindings.o', OUT / 'original-addresses.o',
     OUT / 'LegacyDisplayProbe.o', OUT / 'LegacyDisplaySupport27.o', gop_late,
     OUT / 'KeyStoreProbe.o', keyevents_late, *aes_objects, *input_objects])

def source_name(p):
    p = Path(p)
    try:
        return str(p.relative_to(ROOT))
    except ValueError:
        return str(p)

sources = [
    ROOT / 'drivers/GopFramebuffer/NativeLegacyDisplay.cpp',
    ROOT / 'drivers/GopFramebuffer/NativeLegacyRequest.h',
    ROOT / 'drivers/GopFramebuffer/NativeGOPPresenter.cpp',
    ROOT / 'drivers/GopFramebuffer/NativeGOPWire.h',
    source,
    keystore_source,
    ROOT / 'drivers/AppleKeyStoreState/NativeKeyStoreEvents.cpp',
    aes_source, ROOT / 'drivers/SoftwareAES/OriginalAESABI.h', aes_probe, aes_fixture,
    hid_probe, ROOT / 'kits/wuji/ButtonProbe.cpp', ROOT / 'kits/wuji/TouchProbe.cpp', ROOT / 'kits/wuji/WujiTouchCore.c', ROOT / 'kits/wuji/WujiBacklight.cpp',
    ROOT / 'kits/wuji/WujiDisplayStandby.cpp', Path(__file__).resolve().with_name(f'hid-device-{BUILD}.json'),
    ROOT / 'kits/wuji/WujiWifi.c', ROOT / 'kits/wuji/WujiWifiProbe.cpp', ROOT / 'kits/wuji/WifiNet.cpp', ROOT / 'scripts/build-ath12k-wifi.py',
    ROOT / 'kits/wuji/ShengAudioService.cpp', ROOT / 'kits/wuji/ShengAudioAbi.h', ROOT / 'kits/wuji/WujiAudio.cpp',
    ROOT / 'kits/wuji/WujiThermalLevel.cpp', ROOT / 'kits/wuji/WujiThermalLevel.h',
    ROOT / 'kits/wuji/QcomRpmh.c', ROOT / 'kits/wuji/Sm8850Platform/Sm8850Rpmh.c', ROOT / 'kits/wuji/WujiWcnPower.c',
    WIFI / 'tools/source-lock.json', *sorted(WIFI_PATCHES.glob('*.patch')),
]
(OUT / 'build-report.json').write_text(json.dumps(dict(
    source_sha256={source_name(p): sha(p) for p in sources},
    generated_abi_sha256=sha(OUT / 'OriginalLegacyFramebufferABI.h'),
    compiled_object_sha256=sha(obj),
    late_object_sha256=sha(late),
    archive_sha256=sha(archive),
    owned_slots=owned,
    native_slots=native,
), indent=2) + '\n')
print(f'NativeLegacyDisplay (wuji {BUILD}): built {archive.name} ({archive.stat().st_size} bytes)')
