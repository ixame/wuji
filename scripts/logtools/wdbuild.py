# Rebuild the Data image: the build's Data seed (.dbr) overlaid with the pages pulled by wdpull.py.
# usage: wdbuild.py DIR [SEED]   (SEED default $WUJI_HOME/seed/wuji-data-24A446.dbr). Writes DIR/data.img (sparse).
import json, struct, os, sys
from pathlib import Path
D=sys.argv[1]
seed=open(sys.argv[2] if len(sys.argv)>2 else Path(os.environ.get('WUJI_HOME') or Path.home()/'code/unixnu')/'seed/wuji-data-24A446.dbr','rb').read()
magic,ver,page,logical,count=struct.unpack_from('<8sIIQQ',seed)
out=open(D+'/data.img','wb'); out.truncate(logical)
cur=32+count*16
for i in range(count):
    off,ln=struct.unpack_from('<QQ',seed,32+i*16)
    out.seek(off); out.write(seed[cur:cur+ln]); cur+=ln
r=json.load(open(D+'/runs.json'))
for k,(s,n) in enumerate(r['ranges']):
    f=open(D+f'/range{k}.bin','rb')
    for rs,rn in r['runs']:
        if s<=rs<s+n:
            f.seek((rs-s)*4096); out.seek(rs*4096); out.write(f.read(rn*4096))
out.close(); print('ok', logical)
