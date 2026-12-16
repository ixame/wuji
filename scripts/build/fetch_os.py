"""Fetch one member of the iPadOS 27.0.1 (24A446) IPSW by HTTP range reads and decrypt it (AEA), as UniXNU's fetch does.

usage: python3 scripts/build/fetch_os.py [MEMBER]     (default 043-68950-668.dmg.aea, the OS system volume)
Writes $WUJI_HOME/UniXNU/out/ipsw/24A446/MEMBER (+ .json record) and its decrypted image next to it; resumes nothing, so a
partial download is restarted. With the full IPSW at UNIXNU_IPSW (scripts/build/env.sh) the UniXNU tools read it locally and this
script is not needed. The IPSW and every image from it are Apple's: they stay outside git.
"""
import hashlib
import io
import json
import os
import sys
import time
import zipfile
from pathlib import Path

home = Path(os.environ.get('WUJI_HOME') or Path.home() / 'code/unixnu')
sys.path.insert(0, str(home / 'UniXNU/scripts'))
from unixnu.ipsw import RangeFile, decrypt_aea  # noqa: E402

url = "https://updates.cdn-apple.com/2026FallFCS/6074e110-d48d-40c2-b0e8-b611520941a3/iPad17,1,iPad17,2,iPad17,3,iPad17,4_27.0.1_24A446_Restore.ipsw"
name = sys.argv[1] if len(sys.argv) > 1 else '043-68950-668.dmg.aea'
dest = home / 'UniXNU/out/ipsw/24A446' / name
dest.parent.mkdir(parents=True, exist_ok=True)
rec = dest.with_suffix(dest.suffix + '.json')
if not (dest.is_file() and rec.is_file()):
    rf = RangeFile(url)
    z = zipfile.ZipFile(io.BufferedReader(rf, 8 << 20))
    info = z.getinfo(name)
    part = dest.with_suffix('.partial'); h = hashlib.sha256(); done = 0; t0 = time.time(); last = 0
    with z.open(name) as src, part.open('wb') as out:
        with rf.prefetch(rf.tell(), info.compress_size, 8) if hasattr(rf, 'prefetch') else open('/dev/null') as _:
            while chunk := src.read(8 << 20):
                out.write(chunk); h.update(chunk); done += len(chunk)
                if time.time() - last > 30:
                    last = time.time(); print(f'{done>>20}/{info.file_size>>20} MiB {done/(time.time()-t0)/(1<<20):.1f} MiB/s', flush=True)
    assert part.stat().st_size == info.file_size
    part.rename(dest)
    rec.write_text(json.dumps({'component': 'OS', 'member': name, 'size': info.file_size, 'sha256': h.hexdigest(), 'source': 'remote'}) + '\n')
print('decrypted:', decrypt_aea(dest), flush=True)
