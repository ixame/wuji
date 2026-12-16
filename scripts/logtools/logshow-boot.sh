#!/bin/zsh
# Per-boot unified-log view with macOS /usr/bin/log (works with -D; --archive on a hand-made .logarchive does not).
# usage: logshow-boot.sh DB_DIR BOOT_PREFIX OUTDIR [log show args...]
#   DB_DIR: extracted /private/var/db (holds diagnostics/ and uuidtext/), BOOT_PREFIX: first 8 hex of the boot UUID.
# Copies (clonefile) that boot's tracev3 files + timesync + version.plist into OUTDIR/diagnostics and links uuidtext,
# then runs: log show -D OUTDIR/diagnostics --start 2026-01-01 "$@". Times: machTimestamp * 625/12 ns = kernel seconds.
set -e
DB=$1 B=$2 D=$3; shift 3
mkdir -p $D/diagnostics/{Persist,Special,Signpost}
cp -c $DB/diagnostics/version.plist $D/diagnostics/; cp -c -R $DB/diagnostics/timesync $D/diagnostics/
[[ -e $D/uuidtext ]] || ln -s $DB/uuidtext $D/uuidtext
python3 -I - $DB/diagnostics $B $D/diagnostics <<'PY'
import glob, struct, uuid, shutil, subprocess, sys
src, boot, dst = sys.argv[1:]
for sub in ('Persist', 'Special', 'Signpost'):
    for f in sorted(glob.glob(f'{src}/{sub}/*.tracev3')):
        d = open(f, 'rb').read(512); j = d.find(struct.pack('<I', 0x6102), 0, 256)
        if j >= 0 and str(uuid.UUID(bytes=d[j+8:j+24])).startswith(boot):
            subprocess.run(['cp', '-c', f, f'{dst}/{sub}/'], check=True)
PY
exec /usr/bin/log show -D $D/diagnostics --start '2026-01-01' "$@"
