"""Shared by the stage-*-runtime.py scripts that rehash a Data addon already carrying the AppSync layer."""

def find(addon, work):
    """The AppSync layer (stage-appsync-runtime.py) carries nested Apple code unchanged, whose signature the host's strict check
    calls obsolete; its own staging passes them as system_executables. Its json report keeps only their count, so they are found
    again here: appsync/ Mach-O entries that fail codesign --verify --strict, keyed by their current sha256 (unchanged)."""
    import hashlib, struct, subprocess, zlib
    data, found = addon.read_bytes(), {}
    at, probe = 24, work / 'appsync-probe'
    for _ in range(struct.unpack_from('<I', data, 8)[0]):
        length, mode, size, packed = struct.unpack_from('<IIQQ', data, at)
        at += 24
        name = data[at:at + length - 1].decode()
        at += (length + 7) & ~7
        body = data[at:at + packed]
        at += (packed + 7) & ~7
        if not name.startswith('appsync/'):
            continue
        body = zlib.decompress(body)
        if body[:4] not in (b'\xcf\xfa\xed\xfe', b'\xca\xfe\xba\xbe'):
            continue
        path = probe / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(body)
        if subprocess.run(['codesign', '--verify', '--strict', path], capture_output=True).returncode != 0:
            found[name] = hashlib.sha256(body).hexdigest()
    return found

