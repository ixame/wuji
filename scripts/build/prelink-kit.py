"""Prepare a content-addressed XnuPrelink override without changing the pinned submodule."""
import hashlib
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

source, state, patch = (Path(p).resolve() for p in sys.argv[1:])
if not (source / 'emit_prelink.py').is_file():
    raise SystemExit('Initialize kits/XnuPrelink before using WUJI_FAST_PRELINK')
digest = hashlib.sha256(patch.read_bytes())
files = sorted(p for p in source.rglob('*') if p.is_file() and
               not set(p.relative_to(source).parts).intersection({'.git', '__pycache__'}))
for f in files:
    digest.update(f.relative_to(source).as_posix().encode() + b'\0')
    digest.update(hashlib.sha256(f.read_bytes()).digest())
dest = state / ('XnuPrelink-' + digest.hexdigest())
if not dest.exists():
    with tempfile.TemporaryDirectory(dir=state) as temp:
        stage = Path(temp) / 'kit'
        for src in files:
            target = stage / src.relative_to(source)
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(src, target)
        subprocess.run(['git', 'apply', str(patch)], cwd=stage, check=True)
        if not (stage / 'fileset_match.py').read_text().count('def _pair_sides(') == 1:
            raise SystemExit('XnuPrelink patch was not applied')
        stage.rename(dest)
print(dest)
