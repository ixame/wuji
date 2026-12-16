#!/usr/bin/env python3
"""Stage the wuji audio firmware for the Data addon: the ADSP images and the two amplifier register scripts.

usage: stage-audio-firmware.py OUT [--adsp DIR] [--audio DIR]
Writes OUT/firmware/qcom/adsp/<name> for every file of firmware/adsp/manifest.json, OUT/firmware/audio/aw882xx-34.txt and
aw882xx-37.txt, and OUT/audio-firmware.json; then `UniXNU/scripts/addon-add-dir.py IN.bin OUT.bin firmware OUT/firmware`.
The prefixes are the kernel's own: WujiAudioPas.c kFwRoot/kAdspDir and WujiAudioAmp.c kAudioDir/kScriptFmt/wa_addr.

--adsp DIR defaults to $WUJI_ADSP_FW or ~/code/unixnu/captures/wuji-fw/adsp (the tablet's /vendor/firmware_mnt/image);
--audio DIR defaults to $WUJI_AUDIO_FW or ~/code/unixnu/captures/wuji-fw/audio and must hold the tablet's own
/vendor/firmware/aw882xx_acf.bin, pinned in firmware/audio/manifest.json (the public vendor-tree copy differs: BSTCTRL14 0x42).

The amplifier scripts are made from the acf the way Awinic's driver loads it (aw882xx_dev_init -> aw_dev_reg_fw_update with
aw_dev_reg_value_check, chip 0x2418 = AW88480): the DDE of type 2 (DEFAULT) with dev_index = DT sound-channel (0 -> 0x34,
1 -> 0x37), chip_id 0x2418, profile "Music" and data type 7 (MULTIBIN); its first sub-bin (type 0, REGISTER, 16-bit regs and
values); every pair in file order, with the load-time masks: 0x03 (SYSINTM) = ffff, 0x04 (SYSCTRL) |= ULS_HMUTE | HMUTE | AMPPD |
PWDN (8103), 0x08 I2STXEN (bit 5) cleared. So the script is Android's idle state: replaying it leaves the amp powered down, muted
and with its data output off; the start sequence (PWDN, AMPPD, TX, mutes) is the kernel's. One line per register,
"0xRR 0xVVVV" (WujiAudioAmp.c parse(): the first two 0x numbers of a line), no [idle] part. Comments carry no "0x", because
parse() does not skip them. Nothing is written when any length, checksum or CRC of the acf fails. Never staged: the acf itself, the
ACDB and the .jsn service-registry files (listed in the manifests as not_staged); proprietary bytes never enter git."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct

root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
parser.add_argument('output', type=Path)
parser.add_argument('--adsp', type=Path, default=Path(os.environ.get('WUJI_ADSP_FW') or
                    Path.home() / 'code/unixnu/captures/wuji-fw/adsp'))
parser.add_argument('--audio', type=Path, default=Path(os.environ.get('WUJI_AUDIO_FW') or
                    Path.home() / 'code/unixnu/captures/wuji-fw/audio'))
args = parser.parse_args()


def kernel_string(source, name):
    match = re.search(r'^WA_STR\(' + name + r', "([^"]+)"\);$', (root / 'package' / source).read_text(), re.M)
    if not match:
        raise SystemExit(f'package/{source}: no WA_STR({name})')
    return match.group(1)


def checked(directory, name, expected, manifest):
    data = (directory / name).read_bytes()
    if len(data) != expected['bytes'] or hashlib.sha256(data).hexdigest() != expected['sha256']:
        raise SystemExit(f'{directory / name}: differs from {manifest}')
    return data


fw_root = kernel_string('WujiAudioPas.c', 'kFwRoot')
adsp_prefix = 'firmware/' + kernel_string('WujiAudioPas.c', 'kAdspDir')
audio_prefix = 'firmware/' + kernel_string('WujiAudioAmp.c', 'kAudioDir')
script_fmt = kernel_string('WujiAudioAmp.c', 'kScriptFmt')
if fw_root != '/private/var/ngpu/firmware':
    raise SystemExit(f'WujiAudioPas.c kFwRoot {fw_root} is not the Data addon firmware prefix')
amp_source = (root / 'package/WujiAudioAmp.c').read_text()
match = re.search(r'wa_addr\[WUJI_AUDIO_AMPS\][^=]*= \{(0x[0-9a-f]+), (0x[0-9a-f]+)\};', amp_source)
if not match:
    raise SystemExit('package/WujiAudioAmp.c: no wa_addr table')
amp_addrs = [int(match.group(1), 16), int(match.group(2), 16)]   # index = DT sound-channel = acf dev_index

# --- ADSP: manifest check, and every PT_LOAD with file bytes has its .bNN (adsp.b29/b53 are bss: filesz 0, no file) ---
adsp_manifest = json.loads((root / 'firmware/adsp/manifest.json').read_text())
if adsp_manifest['prefix'] != adsp_prefix:
    raise SystemExit(f'firmware/adsp/manifest.json prefix {adsp_manifest["prefix"]} != WujiAudioPas.c {adsp_prefix}')
adsp = {}
for name, expected in adsp_manifest['files'].items():
    if '/' in name:
        raise SystemExit(f'unsupported firmware name {name}')
    adsp[name] = checked(args.adsp, name, expected, 'firmware/adsp/manifest.json')
for image in ('adsp', 'adsp_dtb'):
    mdt = adsp[image + '.mdt']
    if mdt[:4] != b'\x7fELF' or mdt[4] != 1:
        raise SystemExit(f'{image}.mdt: not ELF32')
    phoff, = struct.unpack_from('<I', mdt, 0x1c)
    phentsize, phnum = struct.unpack_from('<HH', mdt, 0x2a)
    for k in range(phnum):
        filesz, = struct.unpack_from('<I', mdt, phoff + k * phentsize + 16)
        name = f'{image}.b{k:02d}'
        if (filesz > 0) != (name in adsp):
            raise SystemExit(f'{image}.mdt segment {k}: filesz {filesz}, manifest {"has" if name in adsp else "lacks"} {name}')
        if filesz and len(adsp[name]) != filesz:
            raise SystemExit(f'{name}: {len(adsp[name])} bytes, {image}.mdt segment {k} says {filesz}')

# --- Amplifiers: the device acf, parsed and checked as aw882xx_bin_parse.c / aw882xx_device.c do ---
audio_manifest = json.loads((root / 'firmware/audio/manifest.json').read_text())
if audio_manifest['prefix'] != audio_prefix:
    raise SystemExit(f'firmware/audio/manifest.json prefix {audio_manifest["prefix"]} != WujiAudioAmp.c {audio_prefix}')
acf_name = 'aw882xx_acf.bin'
acf = checked(args.audio, acf_name, audio_manifest['sources'][acf_name], 'firmware/audio/manifest.json')
CHIP, PROFILE = 0x2418, b'Music'


def crc8(data):   # aw_dev_parse_crc8_check
    crc = 0
    for byte in data:
        for _ in range(8):
            crc = ((crc ^ 0x18) >> 1 | 0x80) if (crc ^ byte) & 1 else crc >> 1
            byte >>= 1
    return crc


def bin_header(blob, at, what):   # aw_bin header v1.0.0: 60 bytes, checksum = byte sum of bytes 4..59 + data
    if at + 60 > len(blob):
        raise SystemExit(f'{what}: header past the end')
    checksum, header_ver, data_type, _, data_len = struct.unpack_from('<5I', blob, at)
    if header_ver != 0x01000000 or at + 60 + data_len > len(blob):
        raise SystemExit(f'{what}: header version {header_ver:#x} or length {data_len} wrong')
    if checksum != sum(blob[at + 4:at + 60 + data_len]) & 0xffffffff:
        raise SystemExit(f'{what}: checksum wrong')
    chip = blob[at + 24:at + 32].split(b'\0')[0]
    reg_bytes, data_bytes, _ = struct.unpack_from('<3I', blob, at + 32)
    return data_type, data_len, chip, reg_bytes, data_bytes


a_id, = struct.unpack_from('<I', acf, 0)
ddt_size, ddt_num, hdr_offset, hdr_version = struct.unpack_from('<4I', acf, 0x34)
if a_id != 0x0a15f908 or hdr_version != 0x01000000 or ddt_size != 96 * ddt_num or hdr_offset + ddt_size > len(acf):
    raise SystemExit(f'{acf_name}: not an acf v1.0.0.0 (id {a_id:#x}, version {hdr_version:#x}, {ddt_num} DDEs)')
scripts = {}
for i in range(ddt_num):
    at = hdr_offset + 96 * i
    dde_type, = struct.unpack_from('<I', acf, at)
    dev_index, _, _, _ = struct.unpack_from('<4H', acf, at + 20)
    data_type, data_size, data_offset, data_crc = struct.unpack_from('<4I', acf, at + 28)
    profile = acf[at + 44:at + 76].split(b'\0')[0]
    chip_id, = struct.unpack_from('<I', acf, at + 76)
    if data_offset + data_size > len(acf) or crc8(acf[data_offset:data_offset + data_size]) != data_crc:
        raise SystemExit(f'{acf_name} DDE {i}: data outside the file or CRC8 wrong')
    if dde_type != 2 or data_type != 7 or chip_id != CHIP or profile != PROFILE:
        continue
    if dev_index >= len(amp_addrs) or amp_addrs[dev_index] in scripts:
        raise SystemExit(f'{acf_name} DDE {i}: channel {dev_index} unknown or repeated')
    blob = acf[data_offset:data_offset + data_size]
    multi_type, _, chip, _, _ = bin_header(blob, 0, f'DDE {i} multibin')
    count, first = struct.unpack_from('<II', blob, 60)
    if multi_type != 0x2000 or chip != b'AW88480' or count < 1:
        raise SystemExit(f'{acf_name} DDE {i}: multibin type {multi_type:#x} chip {chip} with {count} sub-bins')
    sub = 60 + first
    sub_type, sub_len, chip, reg_bytes, data_bytes = bin_header(blob, sub, f'DDE {i} sub-bin 0')
    pairs_at = sub + 60
    n, = struct.unpack_from('<I', blob, pairs_at)
    if sub_type != 0 or chip != b'AW88480' or (reg_bytes, data_bytes) != (2, 2) or n != (sub_len - 4) // 4 or n > 128:
        raise SystemExit(f'{acf_name} DDE {i}: sub-bin 0 type {sub_type:#x}, {reg_bytes}/{data_bytes}-byte, {n} pairs in {sub_len}')
    pairs = [struct.unpack_from('<HH', blob, pairs_at + 4 + 4 * k) for k in range(n)]
    regs = [r for r, _ in pairs]
    if len(set(regs)) != n or not all(0x03 <= r <= 0x89 for r in regs):
        raise SystemExit(f'{acf_name} DDE {i}: repeated register or one outside 03-89')
    scripts[amp_addrs[dev_index]] = pairs
if sorted(scripts) != sorted(amp_addrs):
    raise SystemExit(f'{acf_name}: Music register sets for {sorted(hex(a) for a in scripts)}, need both amplifiers')

SYSINTM, SYSCTRL, I2SCTRL3 = 0x03, 0x04, 0x08
ULS_HMUTE, HMUTE, AMPPD, PWDN, I2STXEN = 1 << 15, 1 << 8, 1 << 1, 1 << 0, 1 << 5   # BOP_EN (bit 12) stays as the acf has it
acf_sha = hashlib.sha256(acf).hexdigest()
texts = {}
for addr, pairs in scripts.items():
    lines = [f'# aw882xx 4-00{addr:02x}: chip 2418 (AW88480), {acf_name} profile Music (sha256 {acf_sha[:16]}), Android load order.',
             '# Load-time masks of aw_dev_reg_value_check applied: SYSINTM 03 = ffff, SYSCTRL 04 |= 8103 (ULS_HMUTE, HMUTE, AMPPD,',
             '# PWDN), I2SCTRL3 08 bit 5 (I2STXEN) cleared. Made by scripts/stage-audio-firmware.py; never in git.']
    for reg, raw in pairs:
        value = raw
        if reg == SYSINTM:
            value = 0xffff
        elif reg == SYSCTRL:
            value = raw | ULS_HMUTE | HMUTE | AMPPD | PWDN
        elif reg == I2SCTRL3:
            value = raw & ~I2STXEN
        lines.append(f'0x{reg:02x} 0x{value:04x}' + (f'   # acf {raw:04x}' if value != raw else ''))
    texts[script_fmt % addr] = ('\n'.join(lines) + '\n').encode()
for name, text in texts.items():
    if any(b'0x' in line for line in text.splitlines() if line.startswith(b'#')) or b'[idle]' in text:
        raise SystemExit(f'{name}: a comment would be read as a register')

derived = audio_manifest['derived']
if sorted(derived) != sorted(texts):
    raise SystemExit(f'firmware/audio/manifest.json derived {sorted(derived)} != {sorted(texts)}')
for name, text in texts.items():
    if len(text) != derived[name]['bytes'] or hashlib.sha256(text).hexdigest() != derived[name]['sha256']:
        raise SystemExit(f'{name}: generated {len(text)} bytes {hashlib.sha256(text).hexdigest()}, not firmware/audio/manifest.json')

out = args.output.resolve()
for prefix, files in ((adsp_prefix, adsp), (audio_prefix, texts)):
    target = out / prefix
    shutil.rmtree(target, ignore_errors=True)
    target.mkdir(parents=True)
    for name, data in files.items():
        (target / name).write_bytes(data)
    print(f'{target}: {len(files)} files')
(out / 'audio-firmware.json').write_text(json.dumps({
    'adsp': {'prefix': adsp_prefix, 'files': adsp_manifest['files']},
    'audio': {'prefix': audio_prefix, 'files': derived, 'from': {acf_name: audio_manifest['sources'][acf_name]}},
}, indent=2) + '\n')
