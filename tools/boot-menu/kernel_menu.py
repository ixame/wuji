"""Package a Wuji early-XNU slot probe or a two-OS selector. Never writes a device."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import tomllib
from build import compile_keys, require, CONFIG, KEYS

KERNEL = '::/EFI/UniXNU/Payloads/kernel.macho'


def config(raw, mode):
    src = tomllib.loads(raw.decode())
    e = src['entry'][0]
    args = e['args'].split()
    require(src['boot']['default'] == 'xnu' and src['boot']['timeout'] == 0 and
            [x['id'] for x in src['entry']] == ['xnu','reset','shutdown'] and
            e['type'] == 'xnu' and e['path'] == 'Payloads/kernel.macho' and
            'driver' not in src and 'ui' not in src, 'need an unmodified daily payload')
    require('data-persist=2' in args and 'wuji-map=67903739' in args and
            'wuji-autoreset=0' in args and
            not any(x.startswith(('data-reset','wuji-ab','wuji-s=','wuji-le=')) for x in args),
            'unexpected storage or boot parameters')
    require(mode in ('probe','ram-menu','installed-a'), 'unknown mode')
    def command(action):
        s = ' '.join([x for x in args if not x.startswith('wuji-snapshot-exits=')] +
                     ['wuji-ab='+str(action)])
        # Arm the early watchdog only on paths which should always restart.
        if action in (1,2):
            s = s.replace('wuji-autoreset=0','wuji-autoreset=90')
        require(len(s.encode()) <= 1000, 'kernel arguments too long')
        return s
    text = raw.decode()
    def replace(a,b):
        nonlocal text
        require(text.count(a)==1, 'unexpected TOML: '+a[:28])
        text = text.replace(a,b)
    if mode == 'probe':
        replace(json.dumps(e['args']),json.dumps(command(1)))
        e['args'] = command(1)
    else:
        replace('[boot]\ntimeout = 0','[boot]\ntimeout = 10')
        src['boot']['timeout'] = 10
        replace('title = '+json.dumps(e['title']), 'title = "iPadOS"')
        e['title'] = 'iPadOS'
        if mode == 'installed-a':
            replace(json.dumps(e['args']),json.dumps(command(3)))
            e['args'] = command(3)
        choice = dict(e, id='android', title='Android', args=command(2 if mode=='installed-a' else 1))
        reset = '[[entry]]\nid = "reset"'
        replace(reset, '[[entry]]\n'+''.join(k+' = '+json.dumps(v)+'\n' for k,v in choice.items())+'\n'+reset)
        src['entry'].insert(1, choice)
        text += '\n[ui]\ntitle = "Choose Your Operating System"\n[[driver]]\npath = "WujiKeys.efi"\nconnect = true\n'
        src.update(ui={'title':'Choose Your Operating System'},driver=[{'path':'WujiKeys.efi','connect':True}])
    require(tomllib.loads(text)==src,'configuration mismatch')
    return text.encode()


def clear_free(f, start, size):
    # mcopy can leave old Mach-O pages behind on relocation. Only clear clusters
    # that both FAT32 copies mark free, in the private output image.
    f.seek(start)
    boot = f.read(512)
    sector, per, reserved, copies = struct.unpack_from('<HBHB',boot,11)
    count, fat = struct.unpack_from('<II',boot,32)
    require(boot[82:90]==b'FAT32   ' and sector==512 and per==4 and copies==2
            and reserved>0 and count*sector==size and 0<fat<count//2,
            'unknown FAT32 geometry')
    f.seek(start+reserved*sector)
    table = f.read(fat*sector)
    require(table==f.read(len(table)), 'FAT copies differ')
    first = reserved+copies*fat
    clusters = (count-first)//per
    require(0<clusters<=len(table)//4-2, 'invalid data region')
    for i in range(clusters):
        if struct.unpack_from('<I',table,(i+2)*4)[0]==0:
            f.seek(start+(first+i*per)*sector)
            f.write(bytes(per*sector))


def package(base, kernel, dst, mode):
    require(not dst.exists(), 'output exists')
    with base.open('rb') as f:
        header = f.read(4096)
    magic,k,_,size,_,second,_,_,page,version = struct.unpack_from('<8s9I',header)
    start = 4096 + (k+4095)//4096*4096
    require(magic==b'ANDROID!' and page==4096 and not version and not second and
            size==192<<20 and base.stat().st_size==start+size, 'unexpected v0 payload')
    code = kernel.read_bytes()
    require(b'wuji-ab: LUN4 GPT OK' in code and b'wuji-ab: action=' in code,'missing early slot support')
    if mode=='installed-a':
        require(b'wuji-ab: commit' in code, 'read-only kernel')
    with tempfile.TemporaryDirectory(dir=dst.parent) as td:
        d=Path(td)
        out=d/'boot.img'
        shutil.copyfile(base,out)
        out.chmod(0o600)
        def fat(cmd,*a):
            return subprocess.check_output([cmd,'-i',f'{out}@@{start}',*a],timeout=60)
        data=config(fat('mtype',CONFIG),mode)
        cfg=d/'config'
        cfg.write_bytes(data)
        files=[(KERNEL,kernel),(CONFIG,cfg)]
        if mode!='probe':
            files.append((KEYS,compile_keys(d)))
        for name,file in files:
            fat('mcopy','-o',file,name)
            require(fat('mtype',name)==file.read_bytes(), 'FAT mismatch '+name)
        with out.open('r+b') as f:
            clear_free(f,start,size)
            if mode=='installed-a':
                require(header[48:64].strip(b'\0') in (b'',b'wuji',b'Wuji'), 'unexpected board name')
                f.seek(48)
                f.write(b'WujiMenuA-v1'.ljust(16,b'\0'))
            h=hashlib.sha1()
            for off,n in ((page,k),(start,size),(start+size,0)):
                f.seek(off)
                h.update(f.read(n))
                h.update(struct.pack('<I',n))
            f.seek(576)
            f.write(h.digest()+bytes(12))
        for name,file in files:
            require(fat('mtype',name)==file.read_bytes(), 'final FAT mismatch '+name)
        os.link(out,dst)
    print(dst, hashlib.file_digest(dst.open('rb'),'sha256').hexdigest())


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('base',type=Path)
    p.add_argument('kernel',type=Path)
    p.add_argument('destination',type=Path)
    p.add_argument('--mode',choices=['probe','ram-menu','installed-a'],default='probe')
    a=p.parse_args()
    package(a.base,a.kernel,a.destination,a.mode)
