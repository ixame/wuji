#!/usr/bin/env python3
"""Reuse cached RELEASE fileset-reference Mach-O when present; otherwise build it once."""
import argparse
import struct
import subprocess
import sys
from pathlib import Path

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--tree", required=True, type=Path)
    parser.add_argument("--lto", action="store_true")
    args = parser.parse_args()
    root = args.tree.resolve()
    final = root / "build/xnu/fileset-reference/mach.release.bcm2837.unstripped.noctf"
    if final.is_file() and final.stat().st_size > 10 * 1024 * 1024:
        magic = struct.unpack_from("<I", final.read_bytes()[:4], 0)[0]
        if magic == 0xFEEDFACF:
            print(f"wuji-fileset-ref: reusing cached RELEASE reference ({final.stat().st_size} bytes): {final}")
            return
    cmd = [sys.executable, str(root / "scripts/build-fileset-release-reference.py"), "--tree", str(root)]
    if args.lto:
        cmd.append("--lto")
    subprocess.run(cmd, check=True)

if __name__ == "__main__":
    main()
