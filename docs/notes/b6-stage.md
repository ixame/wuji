# b6 stage: audio firmware staging (no kernel code)

Worktree ~/code/unixnu/wuji-align (HEAD 3dd3730). Nothing was built into a kernel, booted, adb'd or committed.
Originals of the edited tracked files: <scratchpad>/b6-orig/stage/{proprietary-files.txt,porting.toml}.

## Changed files
- NEW scripts/stage-audio-firmware.py (shape of stage-wifi-firmware.py). `stage-audio-firmware.py OUT [--adsp DIR] [--audio DIR]`
  (defaults $WUJI_ADSP_FW / $WUJI_AUDIO_FW, else ~/code/unixnu/captures/wuji-fw/{adsp,audio}).
  - Prefixes come from the kernel source: WujiAudioPas.c kFwRoot (/private/var/ngpu/firmware) + kAdspDir (qcom/adsp),
    WujiAudioAmp.c kAudioDir (audio), kScriptFmt (aw882xx-%02x.txt), wa_addr {0x34, 0x37} (index = sound-channel = acf dev_index).
  - ADSP: every firmware/adsp/manifest.json file checked (bytes + sha256); adsp.mdt and adsp_dtb.mdt phdrs checked so a .bNN
    exists exactly when p_filesz > 0 and has that size (adsp.b29 / b53 = bss, filesz 0, correctly absent). 58 files.
  - Amps: the DEVICE acf (sha256 adb968a5...; the public 8db79c0e... is refused, tested) parsed as aw882xx_bin_parse.c does:
    a_id 0x0a15f908, hdr v1.0.0.0, DDE CRC8 (aw_dev_parse_crc8_check) for every DDE, pick type 2 / data_type 7 / chip 0x2418 /
    profile "Music" per dev_index; multibin type 0x2000 + chip "AW88480" + byte-sum checksum; sub-bin 0 type 0, 2/2-byte,
    count == (len-4)/4, no repeated register, all in 0x03-0x89. Any failure: nothing written.
  - Output = Android's load (aw_dev_reg_value_check): 0x03 = ffff, 0x04 |= 0x8103 (ULS_HMUTE|HMUTE|AMPPD|PWDN; BOP_EN bit 12
    left as the acf has it, = 1), 0x08 bit 5 (I2STXEN) cleared; everything else verbatim, file order, 106 lines `0xRR 0xVVVV`
    (+ `# acf VVVV` where masked). No [idle] part. Header comments contain no "0x" (parse() does not skip '#' lines; the script
    asserts this). Derived bytes/sha256 are pinned in firmware/audio/manifest.json and checked on every run.
  - Writes OUT/firmware/qcom/adsp/*, OUT/firmware/audio/aw882xx-{34,37}.txt, OUT/audio-firmware.json (outside firmware/, so not
    in the addon).
- NEW firmware/audio/manifest.json: prefix firmware/audio; sources aw882xx_acf.bin (3580 B, adb968a5...); derived
  aw882xx-34.txt (1632 B, 94dbef70...38f4) and aw882xx-37.txt (1632 B, 0f218149...29b0); not_staged QRD_acdb_cal.acdb
  (3711304 B, 20ddb8ab...d8ac); provenance incl. the 0x42 0x81a0-vs-0x89a0 difference.
- proprietary-files.txt: new "# Audio" section: `audio/aw882xx_acf.bin|adb968a5...` (required) and
  `-audio/QRD_acdb_cal.acdb|20ddb8ab...` (optional, not staged); header lists firmware/audio/manifest.json and the adb pull line.
  extract-files.py entries() parses it (section "Audio").
- porting.toml (audio area): paths + firmware/audio/** + scripts/stage-audio-firmware.py; configuration line says how it is
  staged (was "staged by hand so far"); the "dumps not pinned" limit replaced by the device-vs-public acf fact. tomllib OK.

## Generated scripts (device acf, Music)
- 0x34 and 0x37 differ only at 0x07 (8000 / 8111) and 0x08 (2440 / 2448; acf 2460 / 2468).
- vs the plan's public-based b6-aw882xx-load-34.txt: only 0x42 = 0x81a0 (public 0x89a0). 0x04 0xd343, 0x05 0xc021, 0x25 0xa301,
  0x52 0x0891 as planned.
- Python emulation of today's parse(): 106 pairs per file, 0 from comments; with today's window (0x03 < reg < 0x40) 44 pairs.
  Today's power_up would then end with SYSCTRL = 0xd343 (PWDN|AMPPD|mutes) = amp stays off: safe but silent. The kernel group
  must widen the window to 0x03-0x89 (or 0x7f) and rewrite power_up to Android's start (K4), as planned.

## addon8
`addon-add-dir.py addon7/gpuaddon.bin addon8/gpuaddon.bin firmware audio-stage/firmware` (the documented directory form, as
firmware/peach/README.md; --addon is only for merging another addon and was not needed). owner-trust.bundle,
wifi-service.json, wifi-launchd-cache.json copied unchanged (firmware is data, no CDHash).
- <scratchpad>/addon8/gpuaddon.bin: 92 entries (addon7's 32 byte-identical + 60 new:
  58 firmware/qcom/adsp, 2 firmware/audio), 29,187,872 B (addon7 14,185,608 B: +15.0 MB).
- No join.txt, no wlan_mac, no acf/acdb/.jsn entries (checked); every new entry matches the manifests, mode 0644.
- Payload room: apfs-122's 128 MiB payload.img (which carries addon7) has 19.8 MiB free; addon8 uses 14.3 MiB of it,
  leaving about 5.5 MiB.

## Gaps
- No ACDB in the addon (no consumer yet; pinned only).
- Device path of the ACDB recorded as /vendor/etc/acdbdata/canoe_qrd/QRD_acdb_cal.acdb (vendor-tree layout; not re-verified on
  the tablet).
