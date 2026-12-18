#!/usr/bin/env python3
"""Reuse the cached RELEASE fileset reference only when it was built from the same patched XNU source.

The official builder (build-fileset-release-reference.py) also compares the SDK, the compiler and the
archive hashes, which differ on every CI runner, so it would rebuild for about 10 minutes on each run.
This wrapper keeps the cache across runs but still rebuilds when the patched source changes: a stale
reference names the kernelcache functions after an older kernel.
"""
import argparse
import importlib.util
import json
import os
import subprocess
import sys
from pathlib import Path


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--tree", required=True, type=Path)
    parser.add_argument("--lto", action="store_true")
    args = parser.parse_args()
    root = args.tree.resolve()
    official = root / "scripts/build-fileset-release-reference.py"
    final = root / "build/xnu/fileset-reference/mach.release.bcm2837.unstripped.noctf"
    record = final.with_suffix(".json")
    spec = importlib.util.spec_from_file_location("fileset_reference", official)
    reference = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(reference)
    try:
        saved = json.loads(record.read_text())
        same = (saved["inputs"]["mode"] == ("lto" if args.lto else "snapshot")
                and saved["inputs"]["source"] == reference.tree_hash(root / ".cache/xnu-work")
                and saved["sha256"] == reference.file_hash(final))
    except (OSError, ValueError, KeyError):
        same = False
    if not same and os.environ.get("WUJI_FAST_REF") == "1" and not final.is_file():
        # A new OS profile of the same XNU source (out/<board>/<profile>/<defconfig>/tree): the reference is our own patched
        # xnu-12377 RELEASE kernel, independent of the iOS build, so the sibling profile's reference names the same functions.
        siblings = sorted(root.parents[2].glob("*/*/tree/build/xnu/fileset-reference/mach.release.bcm2837.unstripped.noctf"),
                          key=lambda path: path.stat().st_mtime, reverse=True)
        for sibling in siblings:
            if sibling.resolve() != final.resolve() and sibling.with_suffix(".json").is_file():
                final.parent.mkdir(parents=True, exist_ok=True)
                final.write_bytes(sibling.read_bytes())
                record.write_bytes(sibling.with_suffix(".json").read_bytes())
                print(f"wuji-fileset-ref: WUJI_FAST_REF=1, took the reference of a sibling profile: {sibling}")
                break
    if not same and os.environ.get("WUJI_FAST_REF") == "1" and final.is_file():
        # Local iteration only: a reference of older patches still names every function the change did not touch.
        # The prelink regression policy fails the build if that leaves a new gap; CI never sets this.
        print(f"wuji-fileset-ref: WUJI_FAST_REF=1, reusing the reference of an earlier source: {final}")
        return
    if same:
        print(f"wuji-fileset-ref: cached RELEASE reference matches the patched source: {final}")
        return
    print("wuji-fileset-ref: no reference for this patched source; building it")
    cmd = [sys.executable, str(official), "--tree", str(root)]
    if args.lto:
        cmd.append("--lto")
    subprocess.run(cmd, check=True)


if __name__ == "__main__":
    main()
