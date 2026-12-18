#!/usr/bin/env python3
"""Post-prelink fixup for iPadOS 27 (24A446, 24C69: WUJI_OS_BUILD) on wuji:
1. com.apple.security.sandbox: remap 1 unmapped GOT slot -> _thread_tid
2. com.apple.filesystems.tmpfs (when it is prelinked; board.toml no longer selects it): remap 11 mis-bound vnop_*_desc slots -> new
   kernel _vnop_*_desc
3. com.apple.filesystems.apfs (prelinked for UniXNU's source storage, 0036): the same 6 descriptors, 28 slots, and
   the same unmapped GOT slot as sandbox -> _thread_tid
"""
import os, re, shutil, struct, subprocess, sys
from pathlib import Path

BASE_VM = 0xFFFFFFF007004000

# The original kernelcache's vnodeop_desc of each descriptor APFS reads, as an offset from BASE_VM (checked by the
# vdesc_name string at +8 of each). 24C69 moved the whole table by +0xa40c0.
VNOP_TARGETS_BY_BUILD = {
    "24A446": {
        0x4894D10: "_vnop_readlink_desc",
        0x4894C10: "_vnop_inactive_desc",
        0x4894C50: "_vnop_reclaim_desc",
        0x4894E10: "_vnop_mnomap_desc",
        0x4894E90: "_vnop_pagein_desc",
        0x4894F10: "_vnop_listxattr_desc",
    },
    "24C69": {
        0x4938DD0: "_vnop_readlink_desc",
        0x4938CD0: "_vnop_inactive_desc",
        0x4938D10: "_vnop_reclaim_desc",
        0x4938ED0: "_vnop_mnomap_desc",
        0x4938F50: "_vnop_pagein_desc",
        0x4938FD0: "_vnop_listxattr_desc",
    },
}
BUILD = os.environ.get("WUJI_OS_BUILD", "24A446")
if BUILD not in VNOP_TARGETS_BY_BUILD:
    sys.exit(f"fix-wuji-prelink: no vnop descriptor table for build {BUILD}")
ORIG_VNOP_TARGETS = VNOP_TARGETS_BY_BUILD[BUILD]


def find_nm():
    for cand in ("/opt/homebrew/opt/llvm/bin/llvm-nm", "llvm-nm", "nm"):
        if shutil.which(cand) or Path(cand).exists():
            return cand
    raise RuntimeError("llvm-nm / nm not found")


def get_symbols(km: Path) -> dict[str, int]:
    nm = find_nm()
    out = subprocess.check_output([nm, str(km)], text=True)
    syms = {}
    need = {"_unixnu_fileset_unmapped", "_thread_tid"} | set(ORIG_VNOP_TARGETS.values())
    for line in out.splitlines():
        parts = line.split()
        if len(parts) >= 3 and parts[2] in need:
            syms[parts[2]] = int(parts[0], 16)
    missing = need - set(syms)
    if missing:
        raise RuntimeError(f"Missing symbols in {km}: {sorted(missing)}")
    return syms


def parse_fileset_entries(data: bytes):
    magic, _, _, _, ncmds, _, _, _ = struct.unpack_from("<IIIIIIII", data, 0)
    assert magic == 0xFEEDFACF, f"Not Mach-O 64: {magic:#x}"
    off = 32
    entries = []
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<II", data, off)
        if cmd == 0x80000035:  # LC_FILESET_ENTRY
            vmaddr, fileoff, str_off, _ = struct.unpack_from("<QQII", data, off + 8)
            end = data.index(b"\x00", off + str_off)
            name = data[off + str_off:end].decode("utf-8", errors="replace")
            entries.append((name, vmaddr, fileoff))
        off += cmdsize
    return entries


def entry_segments(data: bytes, fileoff: int):
    magic, _, _, _, ncmds, _, _, _ = struct.unpack_from("<IIIIIIII", data, fileoff)
    assert magic == 0xFEEDFACF
    off = fileoff + 32
    segs = []
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<II", data, off)
        if cmd == 0x19:  # LC_SEGMENT_64
            segname = data[off + 8:off + 24].split(b"\x00", 1)[0].decode("ascii", errors="replace")
            vmaddr, vmsize, foff, fsize = struct.unpack_from("<QQQQ", data, off + 24)
            segs.append((segname, vmaddr, vmsize, foff, fsize))
        off += cmdsize
    return segs


def patch_kernel(km: Path):
    syms = get_symbols(km)
    unmapped_off = syms["_unixnu_fileset_unmapped"] - BASE_VM
    tid_off = syms["_thread_tid"] - BASE_VM
    vnop_map = {
        orig_vm: syms[name] - BASE_VM
        for orig_vm, name in ORIG_VNOP_TARGETS.items()
    }

    buf = bytearray(km.read_bytes())
    entries = parse_fileset_entries(buf)
    sandbox_slots = 0
    tmpfs_vnop_slots = 0
    apfs_vnop_slots = 0
    apfs_tid_slots = 0
    apfs_present = any(name == "com.apple.filesystems.apfs" for name, _, _ in entries)
    tmpfs_present = any(name == "com.apple.filesystems.tmpfs" for name, _, _ in entries)

    for name, _, eoff in entries:
        if name in ("com.apple.security.sandbox", "com.apple.filesystems.apfs"):
            for segname, _, _, foff, fsize in entry_segments(buf, eoff):
                if segname != "__DATA_CONST":
                    continue
                for pos in range(foff, foff + fsize, 8):
                    val = struct.unpack_from("<Q", buf, pos)[0]
                    # Chained rebase pointer: low 36 bits hold target offset from BASE_VM
                    if (val & 0xFFFFFFFFF) == unmapped_off:
                        new_val = (val & ~0xFFFFFFFFF) | tid_off
                        struct.pack_into("<Q", buf, pos, new_val)
                        if name == "com.apple.security.sandbox":
                            sandbox_slots += 1
                        else:
                            apfs_tid_slots += 1
        if name in ("com.apple.filesystems.tmpfs", "com.apple.filesystems.apfs"):
            for segname, _, _, foff, fsize in entry_segments(buf, eoff):
                if segname != "__DATA_CONST":
                    continue
                for pos in range(foff, foff + fsize, 8):
                    val = struct.unpack_from("<Q", buf, pos)[0]
                    low = val & 0xFFFFFFFFF
                    if low in vnop_map:
                        new_val = (val & ~0xFFFFFFFFF) | vnop_map[low]
                        struct.pack_into("<Q", buf, pos, new_val)
                        if name == "com.apple.filesystems.tmpfs":
                            tmpfs_vnop_slots += 1
                        else:
                            apfs_vnop_slots += 1

    print(f"fix-wuji-prelink: sandbox_slots={sandbox_slots} tmpfs_vnop_slots={tmpfs_vnop_slots} apfs_vnop_slots={apfs_vnop_slots}")
    if sandbox_slots != 1:
        raise RuntimeError(f"Expected 1 sandbox slot, patched {sandbox_slots}")
    if tmpfs_present and tmpfs_vnop_slots != 11:
        raise RuntimeError(f"Expected 11 tmpfs vnop slots, patched {tmpfs_vnop_slots}")
    if apfs_present and apfs_tid_slots != 1:
        raise RuntimeError(f"Expected 1 apfs thread_tid slot, patched {apfs_tid_slots}")
    if apfs_present and apfs_vnop_slots != 28:
        raise RuntimeError(f"Expected 28 apfs vnop slots, patched {apfs_vnop_slots}")
    km.write_bytes(buf)


def splice_boot_img(boot_img: Path, payload_img: Path):
    b = bytearray(boot_img.read_bytes())
    assert b[:8] == b"ANDROID!", "Not an Android boot.img"
    ksize = struct.unpack_from("<I", b, 8)[0]
    rsize = struct.unpack_from("<I", b, 16)[0]
    psize = struct.unpack_from("<I", b, 36)[0]
    def align(x): return (x + psize - 1) & ~(psize - 1)
    r_off = align(psize) + align(ksize)
    p = payload_img.read_bytes()
    assert len(p) == rsize, f"payload size mismatch: {len(p)} vs {rsize}"
    b[r_off:r_off + rsize] = p
    boot_img.write_bytes(b)
    print(f"fix-wuji-prelink: spliced {len(p)} bytes into {boot_img} at {r_off:#x}")


def main():
    if len(sys.argv) == 4 and sys.argv[1] == "--splice":
        splice_boot_img(Path(sys.argv[2]), Path(sys.argv[3]))
        return
    if len(sys.argv) < 2:
        sys.exit("usage: fix-wuji-prelink.py <kernel.macho> [boot.img payload.img] | --splice <boot.img> <payload.img>")
    km = Path(sys.argv[1])
    patch_kernel(km)
    if len(sys.argv) == 4:
        splice_boot_img(Path(sys.argv[2]), Path(sys.argv[3]))


if __name__ == "__main__":
    main()
