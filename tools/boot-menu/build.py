"""Package the TB324ZC dual-boot menu into a copy of a built Wuji boot image. Never modify the source image.

UniXNU's own menu is used (iPadOS, Android, Restart, Power off), driven by the side keys through WujiKeys.efi (keys.c);
WujiMenu.efi (menu.c) runs before it for the boot control block's one-shot choice and is the "Android" entry itself.
--own-ui keeps the earlier single-screen menu of menu.c instead of UniXNU's."""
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

HERE = Path(__file__).resolve().parent
HOME = HERE.parents[2]
CONFIG = '::/EFI/UniXNU/unixnu.toml'
APP = '::/EFI/UniXNU/WujiMenu.efi'
KEYS = '::/EFI/UniXNU/WujiKeys.efi'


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
    check_pe(efi, 10)
    subprocess.run(['clang',*shared,'-std=c11',HERE/'host.c','-o',tmp/'test'],check=True)
    subprocess.run([tmp/'test'], check=True)
    return efi


def check_pe(efi, subsystem):
    pe = efi.read_bytes()
    off = struct.unpack_from('<I',pe,60)[0]
    require(pe[off:off+6]==b'PE\0\0\x64\xaa' and struct.unpack_from('<H',pe,off+92)[0]==subsystem,
            f'expected an ARM64 EFI image of subsystem {subsystem}')


def compile_keys(tmp):
    """WujiKeys.efi: a boot-service driver (subsystem 11), so it stays loaded for the menu."""
    inc = HOME/'uefi-wuji/Mu_Basecore/MdePkg/Include'
    shared = ['-ffreestanding', '-fshort-wchar', '-Wall', '-Werror', '-I', inc, '-I', inc/'AArch64',
              '-I', HERE.parents[1]/'package']
    obj, efi = tmp/'keys.obj', tmp/'WujiKeys.efi'
    subprocess.run(['clang','--target=aarch64-pc-windows-msvc',*shared,'-Oz','-fno-stack-protector',
                    '-c',HERE/'keys.c','-o',obj],check=True)
    subprocess.run(['lld-link','/machine:arm64','/nodefaultlib','/entry:KeysMain',
                    '/subsystem:efi_boot_service_driver','/timestamp:0',f'/out:{efi}',obj],check=True)
    check_pe(efi, 11)
    subprocess.run(['clang',*shared,'-std=c11',HERE/'keys_host.c','-o',tmp/'keys_test'],check=True)
    subprocess.run([tmp/'keys_test'], check=True)
    return efi


MENU_MAGIC = b'WUJIMENUCFG-v2\0\0'


def set_menu_config(efi, bcb_block, installed, own_ui):
    """Slot encoding in menu_cfg: RAM=0, legacy B=1, A=2."""
    require(installed in (0, 1, 2), 'unknown boot target')
    pe = bytearray(efi.read_bytes())
    at = pe.find(MENU_MAGIC)
    require(at >= 0 and pe.find(MENU_MAGIC, at + 1) < 0, 'menu configuration not found once')
    struct.pack_into('<QII', pe, at + 16, bcb_block, int(installed), int(own_ui))
    efi.write_bytes(pe)


def configure(data, own_ui, timeout):
    config = tomllib.loads(data.decode())
    entries = config['entry']
    require(config['boot']['default']=='xnu' and config['boot']['timeout']==0 and
            [e['id'] for e in entries]==['xnu','reset','shutdown'] and
            entries[0]['type']=='xnu' and 'Wuji' in entries[0]['title'] and
            entries[1].get('action')=='reset' and 'driver' not in config and 'ui' not in config,
            'expected standard Wuji single-boot payload')
    args = entries[0]['args'].split()
    require('data-persist=2' in args and not any(x.startswith('data-reset=') for x in args),
            'expected persistent Data and no reset request')
    expected = tomllib.loads(data.decode())
    if own_ui:
        result = data + b'\n[[driver]]\npath = "WujiMenu.efi"\nconnect = false\n'
        expected['driver'] = [{'path':'WujiMenu.efi','connect':False}]
    else:
        text = data.decode()
        boot, title, reset = '[boot]\ntimeout = 0\n', f'title = {json.dumps(entries[0]["title"])}\n', '[[entry]]\nid = "reset"\n'
        require(text.count(boot)==1 and text.count(title)==1 and text.count(reset)==1, 'unexpected configuration text')
        text = text.replace(boot, f'[boot]\ntimeout = {timeout}\n')
        text = text.replace(title, 'title = "iPadOS"\n')
        text = text.replace(reset, '[[entry]]\nid = "android"\ntitle = "Android"\ntype = "efi"\npath = "WujiMenu.efi"\n'
                            'args = "android"\n' + reset)
        result = (text + '\n[ui]\ntitle = "Choose Your Operating System"\n'
                  '[[driver]]\npath = "WujiKeys.efi"\nconnect = true\n'
                  '[[driver]]\npath = "WujiMenu.efi"\nconnect = false\n').encode()
        expected['boot']['timeout'] = timeout
        expected['entry'][0]['title'] = 'iPadOS'
        expected['entry'].insert(1, {'id':'android','title':'Android','type':'efi','path':'WujiMenu.efi','args':'android'})
        expected['ui'] = {'title':'Choose Your Operating System'}
        expected['driver'] = [{'path':'WujiKeys.efi','connect':True},{'path':'WujiMenu.efi','connect':False}]
    require(tomllib.loads(result.decode())==expected, 'configuration mismatch')
    return result


def package(src, dst, tmp, efi, keys, own_ui, timeout):
    with src.open('rb') as f:
        header = f.read(4096)
    magic, kernel, _, size, _, second, _, _, page, version = struct.unpack_from('<8s9I',header)
    require(magic==b'ANDROID!' and page==4096 and not second and not version,
            'expected Android v0 boot image')
    base = page + ((kernel+page-1)//page)*page
    require(size in (144<<20,176<<20,192<<20) and base+size==src.stat().st_size,'unexpected layout')
    out = tmp/'boot.img'
    shutil.copyfile(src,out)
    out.chmod(0o600)
    def fat(cmd, *args, image=out):
        return subprocess.check_output([cmd,'-i',f'{image}@@{base}',*args],timeout=60)
    cfg = tmp/'unixnu.toml'
    cfg.write_bytes(configure(fat('mtype',CONFIG), own_ui, timeout))
    listing = fat('mdir','-b','::/EFI/UniXNU').upper()
    require(b'WUJIMENU' not in listing and b'WUJIKEYS' not in listing, 'menu already present')
    added = {APP: efi} if own_ui else {APP: efi, KEYS: keys}
    for name, path in added.items():
        fat('mcopy','-o',path,name)
    fat('mcopy','-o',cfg,CONFIG)
    require(fat('mtype',CONFIG)==cfg.read_bytes() and all(fat('mtype',n)==p.read_bytes() for n, p in added.items()),
            'FAT readback failed')
    def files(image):
        return set(fat('mdir','-b','-s','::/',image=image).decode().splitlines())
    original = files(src)
    require(files(out)==original|set(added),'unexpected FAT changes')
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
    parser.add_argument('--bcb-block',type=int,default=0,
                        help='userdata-relative 4 KiB block of the boot control block (the last block of wuji-map.img)')
    target = parser.add_mutually_exclusive_group()
    target.add_argument('--installed',action='store_true',help='legacy boot_b target')
    target.add_argument('--installed-slot',choices=('a','b'),help='explicit iPadOS slot; omit for RAM tests')
    parser.add_argument('--own-ui',action='store_true',help="menu.c's own two-choice screen instead of UniXNU's menu")
    parser.add_argument('--timeout',type=int,default=5,help="UniXNU menu countdown in seconds (the first key stops it)")
    args = parser.parse_args()
    require(1 <= args.timeout <= 30, 'timeout must be 1..30 s')
    require(not args.destination.exists(),'refusing to overwrite an existing image')
    args.destination.parent.mkdir(parents=True,exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.destination.parent) as work:
        tmp = Path(work)
        efi = compile_app(tmp)
        slot = {'a':2,'b':1,None:int(args.installed)}[args.installed_slot]
        set_menu_config(efi, args.bcb_block, slot, args.own_ui)
        keys = None if args.own_ui else compile_keys(tmp)
        package(args.source,args.destination,tmp,efi,keys,args.own_ui,args.timeout)
