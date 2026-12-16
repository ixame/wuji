# Read-only pull of the persisted Data store (pinned file /data/unixnu/wuji-data.img) from Android, for the unified log.
# usage: wdpull.py DIR   (DIR holds bitmap.bin, pulled first; see docs/HANDOFF.md section 4.6). Only pinfile rawreadat and
# sha256sum run on the device: nothing is written. Writes DIR/runs.json and DIR/range<k>.bin; prints k, start, pages, size ok, hash ok.
import hashlib, json, subprocess, sys
D=sys.argv[1]
START=1983; BB=64; BLK=4096
b=open(D+'/bitmap.bin','rb').read()
pres=[i*8+k for i,v in enumerate(b) if v for k in range(8) if v>>k&1]
runs=[]
for i in pres:
    if runs and runs[-1][0]+runs[-1][1]==i: runs[-1][1]+=1
    else: runs.append([i,1])
co=[]
for s,n in runs:
    if co and s-(co[-1][0]+co[-1][1])<=256: co[-1][1]=s+n-co[-1][0]
    else: co.append([s,n])
json.dump({'runs':runs,'ranges':co},open(D+'/runs.json','w'))
for k,(s,n) in enumerate(co):
    off=(START+1+BB+s)*BLK; ln=n*BLK
    cmd=f"/data/local/tmp/pinfile rawreadat /data/unixnu/wuji-data.img /dev/block/by-name/userdata {off} {ln} 2>/dev/null"
    out=D+f'/range{k}.bin'
    h=hashlib.sha256(); tot=0
    with open(out,'wb') as f:
        p=subprocess.Popen(['adb','exec-out',f"su -c '{cmd}'"],stdout=subprocess.PIPE,stdin=subprocess.DEVNULL)
        for c in iter(lambda:p.stdout.read(1<<20),b''):
            h.update(c); f.write(c); tot+=len(c)
        p.wait()
    there=subprocess.run(['adb','shell',f"su -c '{cmd} | sha256sum'"],capture_output=True,text=True).stdout.split()[0]
    print(k,s,n,tot==ln,h.hexdigest()==there,flush=True)
