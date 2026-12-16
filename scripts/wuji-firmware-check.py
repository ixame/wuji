"""Reject firmware trees that predate the Wuji 16 GB profile."""
import os
from pathlib import Path

platform = Path(os.environ["UNIXNU_UEFI"]) / "Platforms/Lenovo/wujiPkg"
dsc = (platform / "wuji.dsc").read_text()
memory = (platform / "Library/MemoryMapLib/MemoryMapLib.c").read_text()
if ("-DWUJI_RAM16=1" not in dsc or "WUJI_HIGH_RAM_SIZE 0x310000000ULL" not in memory
        or "PcdPlatformBootTimeOut|1" not in dsc):
    raise SystemExit("Wuji 16 GB requires matching uefi-wuji with WUJI_RAM16 and 1s BDS")
