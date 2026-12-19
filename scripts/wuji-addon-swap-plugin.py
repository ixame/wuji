#!/usr/bin/env python3
"""Put a rebuilt Adreno Metal plugin into an existing wuji addon, without restaging the addon's other layers.

  wuji-addon-swap-plugin.py ADDON_DIR NEW_PLUGIN_DIR OLD_TRUST_JSON OUT_DIR

ADDON_DIR holds gpuaddon.bin (NGPUADD2, UniXNU scripts/make-gpu-addon.py) and owner-trust.bundle (owner modules, then Apple's).
NEW_PLUGIN_DIR is a build/adreno-metal-plugin27 output (NativeAdrenoMetal.bundle, trust.json); OLD_TRUST_JSON is the trust.json
of the plugin build the addon carries now. Every addons/NativeAdrenoMetal.bundle/* file of the addon is replaced by the new
build's file of the same name (the set of files must be the same), and every CDHash of OLD_TRUST_JSON found in an owner module is
replaced by the new build's (entries stay sorted, as the kernel's binary search needs). Apple's modules are kept byte for byte.
OUT_DIR gets gpuaddon.bin and owner-trust.bundle; the other files of ADDON_DIR are copied. Nothing proprietary is written to git."""
import hashlib, json, shutil, struct, sys, zlib
from pathlib import Path

PREFIX = 'addons/NativeAdrenoMetal.bundle/'


def read_addon(data):
    if data[:8] != b'NGPUADD2':
        sys.exit('not an NGPUADD2 addon')
    count = struct.unpack_from('<I', data, 8)[0]
    at, files = 24, []
    for _ in range(count):
        length, mode, size, packed = struct.unpack_from('<IIQQ', data, at)
        at += 24
        path = data[at:at + length - 1].decode()
        at += (length + 7) & ~7
        body = zlib.decompress(data[at:at + packed])
        at += (packed + 7) & ~7
        if len(body) != size:
            sys.exit(f'{path}: size mismatch')
        files.append([path, mode, body])
    return files


def write_addon(files):
    out = bytearray(b'NGPUADD2' + struct.pack('<IIQ', len(files), 0, 0))
    for path, mode, body in files:
        name = path.encode() + b'\0'
        packed = zlib.compress(body, 9)
        out += struct.pack('<IIQQ', len(name), mode, len(body), len(packed))
        out += name + bytes(-len(name) % 8) + packed + bytes(-len(packed) % 8)
    struct.pack_into('<Q', out, 16, len(out))
    return bytes(out)


def main():
    if len(sys.argv) != 5:
        sys.exit(__doc__)
    addon, plugin, old_trust, out = (Path(a) for a in sys.argv[1:])
    new = json.loads((plugin / 'trust.json').read_text())
    old = json.loads(old_trust.read_text())
    files = read_addon((addon / 'gpuaddon.bin').read_bytes())
    original_total = struct.unpack_from('<Q', (addon / 'gpuaddon.bin').read_bytes(), 16)[0]
    if original_total != (addon / 'gpuaddon.bin').stat().st_size:
        print(f'note: the addon header total ({original_total}) is not the file size; the output records its own size')
    bundle = plugin / 'NativeAdrenoMetal.bundle'
    have = {f[0][len(PREFIX):] for f in files if f[0].startswith(PREFIX)}
    built = {str(p.relative_to(bundle)) for p in bundle.rglob('*') if p.is_file()}
    if have != built:
        sys.exit(f'bundle file sets differ: only in addon {sorted(have - built)}, only in build {sorted(built - have)}')
    changed = 0
    for f in files:
        if f[0].startswith(PREFIX):
            body = (bundle / f[0][len(PREFIX):]).read_bytes()
            changed += body != f[2]
            f[2] = body
    swap = {bytes.fromhex(old[k]): bytes.fromhex(new[k]) for k in ('cdhash', 'daemon_cdhash', 'turnip_cdhash')
            if k in old and k in new and old[k] != new[k]}
    trust = (addon / 'owner-trust.bundle').read_bytes()
    count = struct.unpack_from('<I', trust)[0]
    offsets = list(struct.unpack_from(f'<{count}I', trust, 4)) + [len(trust)]
    modules = [bytearray(trust[offsets[i]:offsets[i + 1]]) for i in range(count)]
    replaced = 0
    for module in modules[:-2]:   # the last two are Apple's static and System modules
        version, entries = struct.unpack_from('<I', module)[0], struct.unpack_from('<I', module, 20)[0]
        if version != 2 or len(module) != 24 + 24 * entries:
            sys.exit('owner module is not a complete version-2 trust cache')
        rows = [bytes(module[24 + 24 * i:48 + 24 * i]) for i in range(entries)]
        moved = [swap[r[:20]] + r[20:] if r[:20] in swap else r for r in rows]
        if moved != rows:
            replaced += sum(a != b for a, b in zip(rows, moved))
            moved.sort(key=lambda r: r[:20])
            if len({r[:20] for r in moved}) != len(moved):
                sys.exit('duplicate CDHash after the swap')
            module[24:] = b''.join(moved)
    if changed == 0 or replaced == 0:
        sys.exit(f'nothing to swap (files changed {changed}, CDHashes replaced {replaced})')
    out.mkdir(parents=True, exist_ok=True)
    for item in addon.iterdir():
        if item.is_file() and item.name not in ('gpuaddon.bin', 'owner-trust.bundle'):
            shutil.copy2(item, out / item.name)
    (out / 'gpuaddon.bin').write_bytes(write_addon(files))
    head = struct.pack('<I', count)
    at = 4 + 4 * count
    table = []
    for module in modules:
        table.append(at)
        at += len(module)
    (out / 'owner-trust.bundle').write_bytes(head + struct.pack(f'<{count}I', *table) + b''.join(modules))
    print(f'swapped {changed} bundle files and {replaced} CDHashes -> {out}')
    print(f'gpuaddon.bin sha256 {hashlib.sha256((out / "gpuaddon.bin").read_bytes()).hexdigest()}')


if __name__ == '__main__':
    main()
