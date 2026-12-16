# Extract files from an APFS image (wdbuild.py's data.img) with UniXNU-aston's read-only scripts/apfs-read.py.
# usage: bulkget.py IMG OUTDIR PREFIX...   e.g. /db/diagnostics /db/uuidtext /mobile/Library/Logs/CrashReporter
import importlib.util, os, sys
from pathlib import Path
spec=importlib.util.spec_from_file_location('ar',str(Path(os.environ.get('WUJI_HOME') or Path.home()/'code/unixnu')/'refs/UniXNU-aston/scripts/apfs-read.py')); m=importlib.util.module_from_spec(spec); spec.loader.exec_module(m)
img, out = sys.argv[1], sys.argv[2]; prefixes = sys.argv[3:]
nx=m.Container(img); v=m.Volume(nx,0); v.load()
n=0; bad=[]
for path, oid in v.paths():
    if not any(path.startswith(p) for p in prefixes): continue
    dst=os.path.join(out, path.lstrip('/'))
    if oid in v.children:
        os.makedirs(dst, exist_ok=True); continue
    info=v.inodes.get(oid)
    if not info or info[1] & 0o170000 != 0o100000: continue
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    try:
        open(dst,'wb').write(v.data(oid)); n+=1
    except SystemExit as e:
        bad.append((path,str(e)))
print(n,'files'); [print('SKIP',p,e) for p,e in bad]
