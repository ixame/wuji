"""Package a separate TB324ZC RAM boot menu. Never modify the source image."""
import argparse
import hashlib
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import tomllib

HERE = Path(__file__).resolve().parent
HOME = HERE.parents[2]
CONFIG = '::/EFI/UniXNU/unixnu.toml'
APP = '::/EFI/UniXNU/WujiMenu.efi'


def require(value, why):
    if not value:
        raise ValueError(why)


def compile_app(tmp):
    inc = HOME/'uefi-wuji/Mu_Basecore/MdePkg/Include'
    font = HOME/'UniXNU/package/UniXNUPkg/Library/UniXNULib/Font.c'
    (tmp/'font.inc').write_text(font.read_text().replace('#include "Internal.h"',
                                                         '#define UNIXNU_GLYPH_HEIGHT 19'))
    shared = ['-ffreestanding', '-fshort-wchar', '-Wall', '-Werror', '-I', inc,
              '-I', inc/'AArch64', '-I', tmp]
    obj, efi = tmp/'menu.obj', tmp/'WujiMenu.efi'
    subprocess.run(['clang','--target=aarch64-pc-windows-msvc',*shared,'-Oz',
                    '-fno-stack-protector','-c',HERE/'menu.c','-o',obj],check=True)
    subprocess.run(['lld-link','/machine:arm64','/nodefaultlib','/entry:MenuMain',
                    '/subsystem:efi_application','/timestamp:0',f'/out:{efi}',obj],check=True)
    pe = efi.read_bytes()
    off = struct.unpack_from('<I',pe,60)[0]
    require(pe[off:off+6]==b'PE\0\0\x64\xaa' and struct.unpack_from('<H',pe,off+92)[0]==10,
            'expected ARM64 EFI application')
    subprocess.run(['clang',*shared,'-std=c11',HERE/'host.c','-o',tmp/'test'],check=True)
    subprocess.run([tmp/'test'], check=True)
    return efi


def configure(data):
    config = tomllib.loads(data.decode())
    entries = config['entry']
    require(config['boot']['default']=='xnu' and config['boot']['timeout']==0 and
            [e['id'] for e in entries]==['xnu','reset','shutdown'] and
            entries[0]['type']=='xnu' and 'Wuji' in entries[0]['title'] and
            entries[1].get('action')=='reset' and 'driver' not in config,
            'expected standard Wuji single-boot payload')
    args = entries[0]['args'].split()
    require('data-persist=2' in args and not any(x.startswith('data-reset=') for x in args),
            'expected persistent Data and no reset request')
    result = data + b'\n[[driver]]\npath = "WujiMenu.efi"\nconnect = false\n'
    after = tomllib.loads(result.decode())
    require(after.pop('driver')==[{'path':'WujiMenu.efi','connect':False}] and after==config,
            'configuration mismatch')
    return result


def package(src, dst, tmp, efi):
    with src.open('rb') as f:
        header = f.read(4096)
    magic, kernel, _, size, _, second, _, _, page, version = struct.unpack_from('<8s9I',header)
    require(magic==b'ANDROID!' and page==4096 and not second and not version,
            'expected Android v0 boot image')
    base = page + ((kernel+page-1)//page)*page
    require(size in (144<<20,176<<20) and base+size==src.stat().st_size,'unexpected layout')
    out = tmp/'boot.img'
    shutil.copyfile(src,out)
    out.chmod(0o600)
    def fat(cmd, *args, image=out):
        return subprocess.check_output([cmd,'-i',f'{image}@@{base}',*args],timeout=60)
    cfg = tmp/'unixnu.toml'
    cfg.write_bytes(configure(fat('mtype',CONFIG)))
    require(b'WUJIMENU' not in fat('mdir','-b','::/EFI/UniXNU').upper(), 'menu already present')
    fat('mcopy','-o',efi,APP)
    fat('mcopy','-o',cfg,CONFIG)
    require(fat('mtype',CONFIG)==cfg.read_bytes() and fat('mtype',APP)==efi.read_bytes(),
            'FAT readback failed')
    def files(image):
        return set(fat('mdir','-b','-s','::/',image=image).decode().splitlines())
    original = files(src)
    require(files(out)==original|{APP},'unexpected FAT changes')
    for name in sorted(original):
        if name.endswith('/') or name==CONFIG:
            continue
        require(fat('mtype',name,image=src)==fat('mtype',name),f'changed payload: {name}')
    with src.open('rb') as a, out.open('rb') as b:
        require(a.read(base)==b.read(base) and src.stat().st_size==out.stat().st_size,
                'firmware/header changed')
    # Android v0 id covers the unpadded kernel, ramdisk and empty second stage.
    with out.open('r+b') as f:
        digest = hashlib.sha1()
        for offset, length in ((page,kernel),(base,size),(base+size,0)):
            f.seek(offset)
            digest.update(f.read(length))
            digest.update(struct.pack('<I',length))
        f.seek(576)
        f.write(digest.digest()+bytes(12))
    os.link(out,dst)
    with dst.open('rb') as f:
        print(dst, hashlib.file_digest(f,'sha256').hexdigest())


if __name__=='__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source',type=Path)
    parser.add_argument('destination',type=Path)
    args = parser.parse_args()
    require(not args.destination.exists(),'refusing to overwrite an existing image')
    args.destination.parent.mkdir(parents=True,exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.destination.parent) as work:
        tmp = Path(work)
        package(args.source,args.destination,tmp,compile_app(tmp))
