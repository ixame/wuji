"""Offline GPU mode selection for lab FAT32 boot images. No shared outputs or device I/O."""
import argparse, hashlib, os, re, struct, subprocess, tempfile, time
from pathlib import Path
start=time.perf_counter()
ap=argparse.ArgumentParser()
ap.add_argument('source',type=Path)
ap.add_argument('mode',choices=('legacy500','fixed500','gov'))
ap.add_argument('output',type=Path)
ap.add_argument('--seconds',type=int,choices=(240,600))
a=ap.parse_args()
def check(ok):
    if not ok: raise SystemExit('Unsupported image or arguments. Output not published.')
def config(path):
    return subprocess.check_output(['mtype','-i',f'{path}@@{base}','::/EFI/UniXNU/unixnu.toml'])
b=bytearray(a.source.read_bytes())
base=len(b)-144*1024*1024
check(base>0 and b[:8]==b'ANDROID!' and b[base+82:base+90]==b'FAT32   ')
def read(pos,fmt='<I'): return struct.unpack_from(fmt,b,pos)[0]
sector=read(base+11,'<H')
cluster=sector*b[base+13]
check(sector==512 and cluster==2048 and read(base+32)*sector==len(b)-base)
reserved=read(base+14,'<H')
first=base+sector*(reserved+b[base+16]*read(base+36))
entry=b.find(b'UNIXNU~1TOM ',first)
check(entry>=first and entry%32==0 and b.count(b'UNIXNU~1TOM ',first)==1)
idx=(read(entry+20,'<H')<<16)+read(entry+26,'<H')
check(2<=idx<2+(len(b)-first)//cluster and (read(base+reserved*sector+4*idx)&0xfffffff)>=0xffffff8)
off=first+cluster*(idx-2)
old=config(a.source)
check(len(old)==read(entry+28)<cluster and b[off:off+cluster]==old.ljust(cluster,b'\0'))
lines=re.findall(rb'^args = "([^"]+)"$',old,re.M)
check(len(lines)==1)
words=lines[0].decode('ascii').split()
def one(key):
    found=[x for x in words if x.startswith(key+'=')]
    check(len(found)==1)
    return found[0]
check(not any(x.startswith(('data-reset=','pandora_gpu_bw=')) for x in words))
# Never inherit a higher ceiling from a lab image.
words = [w for w in words if not w.startswith(('wg-max=', 'wg-log='))]
if a.mode == 'gov':
    check(b'Wuji native: start' in b[base:] and b'wg-max\0' in b[base:] and b'wg-log\0' in b[base:])
    words.extend(['wg-log=1', 'wg-max=500'])
flag=one('wuji-f')
flags=int(flag.split('=')[1],16)
# Keep display mode intact when switching GPU profiles.
scanout = flags & 0x80000
check((flags & ~0x80000) in (0x25a201be,0x25a201ae,0x2da201ae))
if scanout:
    check(one('early-retire') == 'early-retire=0')
if any(x.startswith('pandora_gpu_perf=') for x in words):
    check(one('pandora_gpu_perf')=='pandora_gpu_perf=9')
    words.remove('pandora_gpu_perf=9')
if a.mode!='gov': words.insert(words.index('fb-bgra=1')+1,'pandora_gpu_perf=9')
newflag={'legacy500':'0x2da201ae','fixed500':'0x25a201ae','gov':'0x25a201be'}[a.mode]
newflag=hex(int(newflag,16) | scanout)
words[words.index(flag)]='wuji-f='+newflag
if a.seconds: words[words.index(one('wuji-autoreset'))]='wuji-autoreset='+str(a.seconds)
line=' '.join(words).encode()
new=old.replace(lines[0],line)
check(len(new)<=cluster and len(line)<=1000 and old.count(lines[0])==1)
b[off:off+cluster]=new.ljust(cluster,b'\0')
struct.pack_into('<I',b,entry+28,len(new))
with tempfile.NamedTemporaryFile(dir=a.output.parent) as tmp:
    tmp.write(b)
    tmp.flush()
    check(config(tmp.name)==new)
    os.link(tmp.name,a.output)
print(a.mode,newflag,len(line),hashlib.sha256(b).hexdigest(),round(time.perf_counter()-start,3),'seconds')
