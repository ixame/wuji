#!/usr/bin/env python3
"""Port a wuji class ABI fixture (legacy-display-*.json, software-aes-*.json, hid-device-*.json, usb-xdci-*.json) to
another kernelcache build of the same iOS major release.

usage: port-abi-fixture.py OLD_FIXTURE NEW_FIXTURE CLASS OLD_KC NEW_KC OLD_METHODS NEW_METHODS \
           --classes OLD_CPP.json,NEW_CPP.json [--fields MAP.json]

OLD/NEW_METHODS are `ipsw kernel cpp --json --methods -c CLASS KC`, OLD/NEW_CPP `ipsw kernel cpp --json KC` (all classes). The port refuses unless the class keeps its slot
count and every slot's PAC diversity, key and override flag (so slot numbers, leaves, caller diversities and names
stay valid). Then:
  slots        each [target, diversity] from the same slot of the new class
  vtable       the new vtable, at the same distance from the class's vtable as before (fixtures differ in +0x10)
  instance_size, bindings __ZTV and gMetaClass: from the class record; C1/C2/D1/D2/D0 and every other function through
               XnuPrelink's fileset_port (unique shape, callees, position), else by the constructor rule below
  checks       [address, bytes]: ported like a binding, and the new address must hold exactly the same bytes
  pure_target  __cxa_pure_virtual, ported like a binding
  offset maps  (display, request, ...) through --fields: {"old offset": "new offset"} per map name, or kept when absent
Anything not ported is listed and the output is not written.
"""
import hashlib
import json
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'UniXNU/kits/XnuPrelink'))
from fileset_port import Functions, port  # noqa: E402
from kc_image import Image, scan  # noqa: E402


def main():
    old_fx, new_fx, cls, old_kc, new_kc, old_m, new_m = sys.argv[1:8]
    fields = json.loads(Path(sys.argv[sys.argv.index('--fields') + 1]).read_text()) if '--fields' in sys.argv else {}
    fx = json.loads(Path(old_fx).read_text())
    a, b = (json.loads(Path(p).read_text())[0] for p in (old_m, new_m))
    am, bm = a['methods'], b['methods']
    if len(am) != len(bm) or any((x.get('pac'), x.get('key'), x.get('overrides')) != (y.get('pac'), y.get('key'), y.get('overrides'))
                                 for x, y in zip(am, bm)):
        sys.exit(f'{cls}: slot layout changed; this fixture needs a new review, not a port')
    old_raw, new_raw = Path(old_kc).read_bytes(), Path(new_kc).read_bytes()
    if hashlib.sha256(old_raw).hexdigest() != fx['kernelcache_sha256']:
        sys.exit('OLD_KC is not the fixture\'s kernelcache')
    paths = sys.argv[sys.argv.index('--classes') + 1].split(',')
    every = [{c['Name']: c for c in json.loads(Path(p).read_text())} for p in paths]
    record = [side[cls] for side in every]
    old, new = Functions(old_kc), Functions(new_kc)
    old_vt, new_vt = int(a['vtable_addr'], 16), int(b['vtable_addr'], 16)
    out = dict(fx)
    out['kernelcache_sha256'] = hashlib.sha256(new_raw).hexdigest()
    out['vtable'] = hex(new_vt + int(fx['vtable'], 16) - old_vt)
    if isinstance(fx['slots'], list):
        if len(fx['slots']) != len(bm):
            sys.exit('slot count differs from the class record')
        out['slots'] = []
        for i, (old_slot, x, y) in enumerate(zip(fx['slots'], am, bm)):
            if int(old_slot[0], 16) != int(x['target'], 16):
                sys.exit(f'slot {i}: fixture {old_slot[0]} is not the class record {x["target"]}')
            out['slots'].append([y['target'], old_slot[1]])
    failed = []
    ztv_old = old_vt - 0x10

    def vtable_user(side, raw, ztv):
        """The functions that reference the class's vtable base (constructors), in address order."""
        image = Image(raw)
        users = []
        for start in side.starts:
            entry = side.owner[start]
            code = Image(raw, image.entries[entry][1]).read(start, side.ends[start] - start)
            if any(t == ztv for _, t, _ in scan(code, start)[1]):
                users.append(start)
        return users

    anchors = None

    def by_constructor(address):
        """Same distance in function order from the first constructor, same size."""
        nonlocal anchors
        if anchors is None:
            o, n = vtable_user(old, old_raw, ztv_old), vtable_user(new, new_raw, new_vt - 0x10)
            # Same count, same sizes and same spacing on both sides: anchor on the first.
            shape = lambda side, users: [(side.ends[u] - u, u - users[0]) for u in users]
            anchors = (o[0], n[0]) if o and n and shape(old, o) == shape(new, n) else ()
        if not anchors:
            return None
        o, n = anchors
        entry = old.owner[o]
        if old.owner.get(address) != entry or new.owner.get(n) != entry:
            return None
        k = old.order[entry].index(address) - old.order[entry].index(o)
        j = new.order[entry].index(n) + k
        if not 0 <= j < len(new.order[entry]):
            return None
        moved = new.order[entry][j]
        same = new.ends[moved] - moved == old.ends[address] - address
        return moved if same else None

    def ported(text, what):
        address = int(text, 16)
        if address == ztv_old:
            return hex(new_vt - 0x10)
        moved, note = port(old, new, address)
        if moved is None:
            moved = by_constructor(address)
        if moved is None:
            failed.append(f'{what} {text}: {note}; not at a fixed, same-size distance from the constructor either')
            return text
        return hex(moved)

    if int(fx['instance_size'], 16) != record[0]['Size']:
        sys.exit('instance_size differs from the old class record')
    out['instance_size'] = hex(record[1]['Size'])
    if 'bindings' in out:
        out['bindings'] = {}
        for name, value in fx['bindings'].items():
            if name.endswith('gMetaClassE'):
                owner = re.match(r'__ZN(\d+)', name)
                owner = name[owner.end():owner.end() + int(owner.group(1))]
                if int(value, 16) != every[0][owner]['MetaPtr']:
                    sys.exit(f'{name} differs from the old class record')
                out['bindings'][name] = hex(every[1][owner]['MetaPtr'])
            else:
                out['bindings'][name] = ported(value, name)
    if 'pure_target' in out:
        out['pure_target'] = ported(fx['pure_target'], 'pure_target')
    if 'checks' in out:
        image = Image(new_raw)
        out['checks'] = []
        for address, code in fx['checks']:
            moved = ported(address, 'check')
            if moved != address:
                at = int(moved, 16)
                for entry, (_, fileoff) in image.entries.items():
                    try:
                        data = Image(new_raw, fileoff).read(at, len(code) // 2)
                        break
                    except ValueError:
                        continue
                else:
                    data = b''
                if data.hex() != code:
                    failed.append(f'check {address} -> {moved}: bytes differ ({data.hex()} != {code})')
            out['checks'].append([moved, code])
    for name, mapping in fields.items():
        if name not in fx:
            failed.append(f'--fields names {name}, which the fixture lacks')
            continue
        out[name] = {k: (int(mapping[str(v)], 0) if str(v) in mapping else v) for k, v in fx[name].items()}
        missing = [k for k, v in fx[name].items() if str(v) not in mapping]
        if missing:
            failed.append(f'{name}: no new offset for {missing}')
    print(json.dumps({'failed': failed}, indent=1))
    if failed and '--force' not in sys.argv:
        sys.exit(1)
    Path(new_fx).write_text(json.dumps(out, indent=1) + '\n')


if __name__ == '__main__':
    main()
