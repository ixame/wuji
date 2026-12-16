# b6 amp stage 2: AW 0x2418 register programming to PLL lock and an unmuted amp (plan, read-only)

Worktree ~/code/unixnu/wuji-align. Nothing was edited, built or booted, and no adb was run.
Builds on apfs-121, where both amps answer: 0x34 and 0x37 report id 0x2418, sysst 0x0000, sysctrl 0x9303 and sysctrl2 0x8000
(captures/apfs-121-b5-1/console-wuji.txt:2253-2257).

## 0. New sources (this changes the premise of b5 §2: no Android dump is needed)

The b5 plan assumed there was no register map for 0x2418 and asked the lead for sysfs `reg` dumps. Both a driver and data now
exist:

- **The Awinic aw882xx driver with pid 2418.** It is in GitHub org `Lenovo-SM8850` (a community LineageOS port of the Lenovo
  SM8850 tablets, wuji included), repo `android_kernel_lenovo_sm8850-modules`, branch `cnb-6.18`, path `lenovo/aw882xx/`. This is
  Awinic's GPL driver, "Copyright (c) 2024 AWINIC" (code V0.0.8-V1.0.4), built as `aw882xx_dlkm.ko`. Copies are in
  `<scratchpad>/lnv/aw/`.
  - The community added one part: `aw882xx_enable_supplies`, gated on `awinic,monitor-supply-microvolt`. The stock wuji DT does
    not have that property.
  - The pid-2418 code is `aw882xx_init.c:982-1077` (`aw_pid_2418_dev_init`) and `aw882xx_init.h:1507-1671`.
- **The board's own amplifier configuration.** It is in repo `proprietary_vendor_lenovo_wuji`, branch `cnb`, at
  `proprietary/vendor/firmware/aw882xx_acf.bin`: 3628 bytes, sha256
  `8db79c0ebebfef48e12290bdaf480cc2f8bb2f9f405f842313dd6389887956a1`. A copy is in `.../scratchpad/lnv/fw/`.
  - The file is a vendor blob extracted from stock firmware. It is not authored by the community.
  - **Cross-check against our own capture:** Android dmesg prints `aw_pid_2418_get_voltage_offset: get vol offset val 64` for both
    amps (apfs-34..111). That value is `(s8)(reg 0x75 & 0xff) << 1`, and the acf writes `0x75 = 0x0020`, which gives 32 << 1 = 64.
  - The lead should still compare `sha256sum /vendor/firmware/aw882xx_acf.bin` on the tablet once Android is up (read-only).
- **Audio configuration from the same device repo** (`android_device_lenovo_wuji`, branch `cnb`, `configs/audio/`):
  `resourcemanager_canoe_qrd.xml`, `mixer_paths_canoe_qrd.xml`, `usecaseKvManager.xml` and `audio_module_config_primary.xml`.
  Copies are in `.../scratchpad/lnv/cfg/`.
- **The ACDB file** `proprietary_vendor_lenovo_wuji/.../acdbdata/canoe_qrd/QRD_acdb_cal.acdb` (3.69 MB) is in `.../scratchpad/lnv/acdb/`.
  It was used only for byte searches (§8).
- **Upstream Linux** (torvalds master, fetched into `.../scratchpad/awlx/`): aw88081.h (AW88081 0x2116, AW88083 0x2407), aw88166.h
  (0x2066), aw88261.h (0x2113), aw88395 (0x2049) and aw88399 (0x2183). **None of them is 0x2418.** aw88261.h is used below only
  for the I2S field layout, and that use is marked as inference.
- **Official references.** sheng/aston have no Awinic code, and pandora has CS35L43s. So this is "ours by necessity". The method,
  though, is the official Android driver's own data and order (feedback: official way first). That beats the b5 read-back replay,
  because register dumps of write-only or self-clearing bits are unreliable (pandora's §5.4 lesson).

Parser and generator scripts are in `.../scratchpad/awtools/`: `acf.py` (header and DDE table), `mb.py` (multibin register sections)
and `gen.py` (Android-effective load lists). Run them with `python3 -I`.

## 1. What 0x2418 is

- **Part:** Awinic **AW88480**. Evidence: the acf DDE `dev_name` is `aw88480`, the multibin `chip_type` is `AW88480`, and the DDE
  `chip_id` is 0x2418.
- **Driver:** Awinic's downstream aw882xx family driver, `PID_2418_ID`. No upstream Linux driver exists.
- **No on-chip DSP.**
  - The acf holds only register sections, plus one 37-byte `[AWEN][0.0.1]<base64>` sub-bin (type 0x12, an auth token, ignored by
    the kernel parse) and a Monitor section.
  - It has no DSP_CFG or DSP_FW section. The register map has no DSP memory window (unlike aw88166's 0x40/0x41).
  - Speaker protection (SKTune) runs **in the ADSP**. An Awinic ACF-format blob (`0x0a15f908`, project "SKTune", custom "awinic")
    is embedded in the ACDB at offset 0x1e1406, and Android dmesg shows `aw882xx_algo_auth_tlv_rw` and `get_copp_en`.
  - The amp plays raw I2S without it.
- **Register access** (aw882xx.c:120-245): 8-bit register address and 16-bit **big-endian** value.
  - Write: `[reg, hi, lo]`.
  - Read: write `[reg]`, repeated start, read 2 bytes.
  - This matches what stage 1 does.

### Register facts for pid 2418 (common aw882xx defines, unless the pid-2418 code overrides them)

| Reg | Name | Bits used by the driver |
|---|---|---|
| 0x00 | ID / SOFT_RST | read: 0x2418. Write **0x55aa** = soft reset (the only write allowed) |
| 0x01 | SYSST (read-only) | UVLS 14, BSTOCS 11, BSTS 9, SWS 8, NOCLKS 5, CLKS 4, OCDS 3, OTHS 1, **PLLS 0** |
| 0x02 | SYSINT (read clears) | UVLI 14, BSTOCI 11, OCDI 3, OTHI 1 |
| 0x03 | SYSINTM | 0xffff = all masked (the driver's default) |
| 0x04 | SYSCTRL | **ULS_HMUTE 15**, BOP_EN 12, **HMUTE 8**, RCV_MODE 7 (1 = receiver), **AMPPD 1** (1 = amp off), **PWDN 0** (1 = power down). Bits 14, 9 and 6 are set by the acf; their meaning is unknown, so copy them verbatim. For pid 2418, bit 13 is not TX enable (that moved to 0x08) |
| 0x05 | SYSCTRL2 | EN_MPD 15, PSM_EN 14, **VOL 9:0** (attenuation; 1023 = mute; the driver's comment gives ~0.094 dB/LSB, and the fade step 64 is ~6 dB) |
| 0x06 | I2SCTRL1 | CHSEL 11:10 (01 left, 10 right). Inferred from the aw88261 layout: I2SMD 9:8, I2SFS 7:6, I2SBCK 5:4, I2SSR 3:0 |
| 0x07 | I2SCTRL2 | per-amp slot selection (§8). Inferred from the aw88261 layout: SLOT_NUM 14:12, TX_SLOTVLD 11:8, RXR 7:4, RXL 3:0 |
| 0x08 | I2SCTRL3 | **I2STXEN bit 5** (V/I feedback data out). Bit 3 differs between the two amps |
| 0x20 / 0x21 / 0x22 | VBAT / TEMP / PVDD | VBAT: 10-bit, full scale 6065 mV. TEMP: 10-bit signed (sign bit 9) |
| 0x25 | DBGCTRL | DITHER_EN 15, **CCO_MUX 13** (1 = bypass, "mode 1"; 0 = divided, "mode 2") |
| 0x2D / 0x30 | TESTOUT / TESTIN | the auth path (AW_ALGO_AUTH_DSP is **not** compiled in). The acf writes 0x30 = 0xefb1 |
| 0x3A | LPC | LPC_DETEN 8 |
| 0x42 | BSTCTRL14 | BST_IPEAK 15:11 |
| 0x52 | NGCTRL3 | NOISE_GATE_EN 0, DSMZTH 7:4 |
| 0x75 | EFCTRL2 | low byte = signed voltage offset (read by the driver) |
| 0x76 | EFRH2 | EF_LOCK_TRIM 15 (1 = trimmed and locked). The driver reads it and logs it only |
| REG_MAX | 0x80 | `aw_dev_reg_dump` reads 0x00..0x7f |

Stage 1's reset values decode as follows:
- sysctrl **0x9303** = ULS_HMUTE + BOP_EN + bit 9 + HMUTE + AMPPD + PWDN, which is fully powered down and muted.
- sysctrl2 **0x8000** = EN_MPD, with VOL 0. VOL 0 is **0 dB, the loudest setting**: the reset volume is not attenuated.
- sysst 0 = nothing running, which is correct while PWDN = 1.

## 2. aw882xx_acf.bin format (header v1.0.0.0) and the parsed content

All fields are little-endian.

```
cfg_hdr (0x50 bytes): u32 a_id = 0x0a15f908 | char project[24] "A1901" | char custom[16] "awinic" | char version[4] |
          u32 author_id | u32 a_ddt_size (= TOTAL table bytes, 576 = 6 x 96, not the entry size) | u32 a_ddt_num = 6 |
          u32 a_hdr_offset = 0x50 | u32 a_hdr_version = 0x01000000 | u32 reserve[3]
DDE v1.0.0.0 (96 bytes each): u32 type (2 = DEFAULT: matched by dev_index = DT sound-channel + chip_id, not by bus/addr) |
          char dev_name[16] | u16 dev_index, dev_bus, dev_addr, dev_profile | u32 data_type (7 MULTIBIN, 10 MONITOR) |
          u32 data_size | u32 data_offset (from file start) | u32 data_crc | char profile_str[32] | u32 chip_id | u32 reserve[4]
```

| DDE | index (channel) | profile | type | offset + size |
|---|---|---|---|---|
| 0 | 0 (amp 0x34) | 0 "Music" | MULTIBIN | 0x290 + 665 |
| 1 | 0 | 10 "Receiver" | MULTIBIN | 0x529 + 665 |
| 2 | 0 | "Monitor" | MONITOR | 0x7c2 + 156 |
| 3 | 1 (amp 0x37) | 0 "Music" | MULTIBIN | 0x85e + 665 |
| 4 | 1 | 10 "Receiver" | MULTIBIN | 0xaf7 + 665 |
| 5 | 1 | "Monitor" | MONITOR | 0xd90 + 156 |

**Multibin (bin header v1.0.0).** Each bin has a 60-byte header:
- `u32 checksum` = the byte sum of header bytes 4..59 plus the data;
- `u32 header_ver` 0x01000000, `u32 data_type`, `u32 data_ver` = 1, `u32 data_len`, `u32 ui_ver`;
- `char chip_type[8]` "AW88480", `u32 reg_byte_len`, `u32 data_byte_len`, `u32 device_addr` = 0x34.

After the multibin header (type 0x2000) comes `u32 n` = 2, then n pairs of `(u32 offset, u32 len)`:
- Sub-bin 0 starts at multibin + 60 + offset0 (0x14). It is type 0 (REGISTER), reg_byte_len 2, data_byte_len 2, data_len 428.
  Its data is `u32 count` = 106, then 106 `{u16 reg, u16 val}` pairs, little-endian, written **in file order**
  (`aw_dev_reg_fw_update`).
- Sub-bin 1 is type 0x12: `[AWEN][0.0.1]...` (37 bytes). It is not used for registers.

**All checksums verify.**

**Music, amp 0x34**, raw acf values in write order:

```
03=ffff 04=d240 05=c021 06=24e8 07=8000 08=2460 09=00ff 0a=29ca 0b=0015 0c=0464 0d=1cfd 0e=82e0 0f=501d 10=d088 11=0700 12=51ed
13=2510 14=45e5 15=5bd1 16=002a 17=9110 18=3329 19=97b7 1a=844b 1b=9b97 1c=014e 1d=1084 1e=1400 25=a301 2f=50b4 30=efb1 31=4768
32=032d 33=010a 34=b087 35=0324 36=0b40 37=6199 38=40a0 3a=1818 3b=5818 3c=2821 3d=d2c1 3e=0000 3f=94e2 40=88c2 41=2916 42=89a0
43=1ff5 44=2000 45=eb15 46=d800 47=00fc 48=00c3 49=3010 4a=7f10 4b=0402 4c=3859 4d=ff80 4e=95a7 4f=01bb 50=6ded 51=7b91 52=0891
53=70db 55=c0d0 56=7021 57=6043 58=49a4 59=2972 5a=66f2 5b=83d1 5c=0208 5d=18d5 5e=4ae9 5f=724d 60=0c20 61=5805 62=3040 63=0001
66..6f=0000 70=0002 71=0000 72=0000 73=0000 74=3406 75=0020 80..89=0000
```

- **Amp 0x37 Music** is identical except **07 = 0x8111** and **08 = 0x2468**.
- **Receiver** (earpiece mode, RCV_MODE bit 7, used for handset calls with dev_1 off) differs in 39 registers.
- **Speaker playback uses "Music" on both amps.** In mixer_paths `<path name="speaker">`, aw_dev_0/1_prof are both "Music" and
  both switches are "Enable".
- Registers not in the list are never written by Android: 0x00-0x02, 0x1f-0x24, 0x26-0x2e, 0x39, 0x54, 0x64, 0x65, 0x76-0x7f.
- The ready-to-use lists, with the load-time masks of §3 already applied, are:
  - `<scratchpad>/b6-aw882xx-load-34.txt`
  - `<scratchpad>/b6-aw882xx-load-37.txt`

  Each holds 106 lines `0xRR 0xVVVV`, with the raw acf value in a comment where the two differ.

## 3. Android's exact sequences (aw882xx.c, aw882xx_device.c), as they run on wuji

The DT gives `sync-load = 1`, so phase_sync makes **every** start do a soft reset plus a full load. `aw-cali-mode "none"`. There is
no `fade-flag` or `mute-sync` (both 0), no `spin-mode` (so no CHSEL rewrite) and no `dc-flag`. The IRQ restart path and the
algorithm-auth DSP path are compiled out.

**Probe.** Rails, then `aw882xx_hw_reset` (reset low, 1 ms, high, 2 ms). Read 0x00 up to 5 times, 5 ms apart, until it is a
known pid. Read 0x76 and log it.

**Init** (`aw882xx_dev_init`, after `request_firmware("aw882xx_acf.bin")`):
1. 0x00 = 0x55aa (soft reset). No delay in the driver.
2. Load profile 0 ("Music"). Each of the 106 pairs passes through `aw_dev_reg_value_check`:
   - 0x03: keep the acf value as int_mask, write **0xffff**;
   - 0x04: OR in **PWDN | AMPPD | HMUTE | ULS_HMUTE** (0x8103). Music 0xd240 is written as **0xd343**;
   - 0x08: remember bit 5 as `txen cfg_val` (= 1 in both amps), write it **cleared** (0x34: 0x2440, 0x37: 0x2448);
   - 0x05: remember VOL 0x021 as init_volume, write it unchanged;
   - 0x25: remember DITHER bit 15 (= 1). 0x3a: remember LPC bit 8 (= 0);
   - everything else is written verbatim, including 0x70-0x75 and 0x80-0x89.
3. vcalb: none for 2418. Fade: off.
4. `aw882xx_device_stop` (below). The amp idles in this state.

**Start** (`aw882xx_start_pa`, run on `mute_stream(unmute)` after hw_params, so the BCLK/WS from LPASS are already running).
Up to 5 attempts of:
1. Soft reset 0x55aa, then the load as above.
2. 0x25 &= ~0x8000 (dither off). 0x3a &= ~0x0100 (LPC off).
3. **0x04 PWDN = 0** (0xd343 -> 0xd342). Wait **2 ms**.
4. PLL check, mode 1: up to 10 polls 2 ms apart of 0x01, requiring `(SYSST & 0x0011) == 0x0011` (**CLKS | PLLS**). If it fails
   (CCO_MUX exists for 2418):
   - mode 2: if 0x25 bit 13 is already 0, fail;
   - otherwise clear it (divided), poll again, set it back (bypass), wait 2 ms, poll again.

   If PLL still fails: dump 0x00-0x7f, set **PWDN = 1**, and fail this attempt.
5. **0x04 AMPPD = 0** (-> 0xd340). Wait **1 ms**.
6. SYSST check. Noise gate 0x52 bit 0 is 1, so the required bits are `BSTS | CLKS | PLLS` = **0x0211**. Up to 10 polls 2 ms apart.
   If it fails:
   - 0x08 TX off;
   - read 0x02 twice;
   - AMPPD = 1, PWDN = 1;
   - fail.
   (Error bits are not tested explicitly. Only these "good" bits are required.)
7. 0x08 bit 5 = cfg_val (**TX on**: 0x2460 / 0x2468).
8. **0x04 ULS_HMUTE = 0** (-> 0x5340).
9. 0x25 |= 0x8000 (dither back on).
10. **0x04 HMUTE = 0** (-> **0x5240**). Fade is off, so there is no ramp.
11. Read 0x02 twice (clear). The monitor, cali-re and vol-offset steps go to the ADSP Awinic module (skip for us). Write 0x03 =
    int_mask (0xffff).

**Stop** (`aw882xx_device_stop`, on mute_stream(mute)):
1. Read 0x02 twice. Write 0x03 = 0xffff.
2. ULS_HMUTE = 1, then HMUTE = 1. Wait 5 ms.
3. 0x08 TX off. Wait 1 ms.
4. AMPPD = 1, then PWDN = 1.

All bit writes are read-modify-write: `aw_i2c_write_bits(reg, mask, val)` reads, ANDs with the inverted mask and ORs in the value.

## 4. Stage 2 on wuji (no ADSP, no I2S clocks): three sub-steps in one look-mode boot

The gate is the same as stage 1 (wuji-f 0x40004). The "config dry run" turns on when `firmware/audio/aw882xx_acf.bin` is present,
as b5 planned for the dump file. So no new bit is used, and no new boot argument.

### Data source

Parse the blob at run time. Do not embed it.
- It is a proprietary vendor file, so it belongs in proprietary-files.txt and is staged by `firmware_tools`, like the ADSP images.
- The kernel-side parser needs about 60 lines:
  1. check `a_id`;
  2. walk the 96-byte DDEs and pick `type 2 && dev_index == channel && chip_id == 0x2418 && profile_str == "Music" && data_type == 7`;
  3. read the multibin header;
  4. take sub-bin 0 at `+60 + u32[+64]`;
  5. verify the byte-sum checksum and `count == (data_len - 4) / 4`;
  6. read 106 LE u16 pairs.
- This **replaces** the `aw882xx-%02x.txt` play/idle text scripts. Their parse window, 0x04 < reg < 0x40, would drop 0x40-0x89
  (boost, PLL, noise gate, DSM) and must not be kept for this chip.
- Fallback, if the parser is too much text: the generated `b6-aw882xx-load-3x.txt` files.
  - They have the same "two hex numbers per line" format that `parse()` reads, after its register filter is changed to 0x03..0x89.
  - The masks are already applied.

### 2a. Read-only survey (both amps; Android parity: `aw_dev_reg_dump`)

- Read 0x00..0x7f, 128 reads per amp, about 30 ms at today's bus timing.
  - Reading 0x02 clears SYSINT. That is harmless with nothing running.
  - Do not read 0x80-0x89: Android never does.
- Log only the registers whose reset value differs from the acf value (expect several dozen), 8 per line.
- Log 0x76 separately: EF_LOCK_TRIM bit 15 should be 1.
- Purpose:
  - The reset defaults become documented (porting.toml).
  - The diff shows exactly what the acf changes.
  - A 0x76 bit 15 of 0 (untrimmed part) is a stop sign for 2b/2c on that amp.

### 2b. Config load dry run (writes; amp output stage stays off throughout)

Per amp, in order:
1. Write 0x00 = 0x55aa (soft reset). Wait 2 ms: a small margin. Android has none, and the extra wait is harmless.
2. Re-read 0x00. It must be 0x2418, otherwise stop for this amp.
3. Read 0x04. It must equal the reset value 0x9303, which proves the soft reset took.
4. Write the 106 pairs of `b6-aw882xx-load-3x` in file order: masks applied, PWDN, AMPPD, HMUTE and ULS_HMUTE all 1, TX off.
5. Read back every register 0x03..0x75 that was written. Log the count of mismatches and the first 8 of them as `reg want got`.
   - Expected: 0 mismatches, or a few self-clearing or reserved bits, which are recorded.
   - **Do not read back 0x80-0x89.**
6. Read 0x01 and 0x02 and log them. Expected: SYSST 0x0000 (or UVLS clear), SYSINT 0.

End state: SYSCTRL 0xd343. This is exactly Android's post-init idle state, so it can stay this way.

### 2c (optional, same boot): the clock-absent power-on test, which is Android's own failure path

1. Write **0x04 = 0xd342** (PWDN = 0; AMPPD, HMUTE and ULS_HMUTE stay 1, so the output stage stays off). Wait 2 ms.
2. Poll 0x01 for 20 ms (10 polls, 2 ms apart). Log each distinct value.
   - Expected: **NOCLKS (bit 5) set, PLLS and CLKS clear**.
   - VBAT can be read from 0x20 here as a sanity check: `(v & 0x3ff) * 6065 / 1023` mV should be close to the battery voltage.
3. Write **0x04 = 0xd343** (PWDN = 1). Read 0x02 twice and log the first value.

This proves the status bits and the clock detector on our hardware before any ADSP work. Android's start does exactly this when
the clocks are missing (step 4 failure: PWDN back to 1), so the test is within Android's behaviour.

**Do not** clear AMPPD, HMUTE or ULS_HMUTE in stage 2. And **never** set I2STXEN.

Expected log, two lines per amp at most:
```
audio amp 0x34: regs 0x00-0x7f: N differ from acf (03:0000>ffff 04:9303>d240 ...), ef 0x76 0x8...
audio amp 0x34: acf Music 106 written, readback 0 mismatches; sysst 0000 sysint 0000; pwdn-0 test: sysst 0020 (no clock), back 0xd343
```

## 5. Stage 5 (with BCLK/WS running from the PRI MI2S graph): the exact power-up

This is a corrected `power_up`, replacing WujiAudioAmp.c:267-291. It also answers critic C6.

**Precondition.** The ADSP graph has started, the PRM PRI_MI2S_IBIT clock (0x100) is at **3.072 MHz**, and pins 122-125 are muxed.

Per amp:

| # | Write / check | Value (amp 0x34; 0x37 differs only in 0x07/0x08) |
|---|---|---|
| 1 | soft reset + 106-pair load (= 2b steps 1-4) | ends with 0x04 = 0xd343, 0x08 = 0x2440 |
| 1a | (first tone only) 0x05 VOL | `(0xc021 & 0xfc00) \| 0x121` = **0xc121** (about 24 dB below the acf's 0x021) |
| 2 | 0x25 &= ~0x8000 | 0xa301 -> 0x2301 |
| 3 | 0x04 = 0xd342 (PWDN = 0), wait 2 ms | |
| 4 | poll 0x01 for `& 0x0011 == 0x0011` (CLKS \| PLLS), 10 x 2 ms; on failure, mode 2 via 0x25 bit 13 (clear, poll, set, 2 ms, poll) | **abort path:** 0x04 = 0xd343, log SYSST, stop |
| 5 | 0x04 = 0xd340 (AMPPD = 0), wait 1 ms | |
| 6 | poll 0x01 for `& 0x0211 == 0x0211` (BSTS \| CLKS \| PLLS), 10 x 2 ms; **also abort if UVLS 14, BSTOCS 11, OCDS 3 or OTHS 1 is set** (stricter than Android) | **abort path:** 0x04 = 0xd343 via AMPPD = 1 then PWDN = 1; read 0x02 twice |
| 7 | (skip TX enable until §8 is resolved; Android sets 0x08 bit 5 here) | |
| 8 | 0x04 = 0x5340 (ULS_HMUTE = 0) | |
| 9 | 0x25 \|= 0x8000 | |
| 10 | 0x04 = **0x5240** (HMUTE = 0): **unmuted, playing** | |
| 11 | read 0x02 twice (log the first), 0x03 = 0xffff | |

Down is Android's stop:
1. From the playing value 0x5240: set 0x04 bit 15 (ULS_HMUTE), giving 0xd240. Then set bit 8 (HMUTE), giving 0xd340.
2. Wait 5 ms. TX off. Wait 1 ms.
3. AMPPD = 1 (0xd342), then PWDN = 1 (0xd343).

Do this before the I2S clock stops. If the clock stops first, the amp sees NOCLKS and mutes itself, which is harmless but pops.

Health while playing:
- SYSST should read `0x0211` plus SWS.
- VBAT is at 0x20, temperature at 0x21.

## 6. What must NOT be written

- **0x00**: anything except 0x55aa.
- **0x01**: read-only.
- **0x02**: read only. A read clears it.
- **0x76-0x7f** (EFRH2 trim lock and the efuse read and lock area).
- **0x2D** (TESTOUT) and **0x39**.
- **0x1f-0x24, 0x26-0x2e, 0x54, 0x64, 0x65**: none of these is in the acf, so Android never writes them.
- In general: **any register or value that is not in the acf list or in the §3/§5 bit operations.** The acf does write 0x2f, 0x30
  (TESTIN), 0x70-0x75 (test and efuse control) and 0x80-0x89. Replay those **byte-exact and only as part of the full list**, as
  Android does on every start. Never write them alone and never "fix" them.
- **0x08 bit 5 (I2STXEN)**: keep it 0 until the SD-line direction is known (§8). With TX on, the amps drive the feedback data line.
  If our graph also drives that line as RX output, the two outputs fight on the board.
- **0x05 VOL**: never below the acf's 0x021 in the bring-up. The reset value 0x000 is the loudest setting, so always load the acf
  (or 0x05) before AMPPD = 0.
- **The rails** (from b5 §5): never vote L12B_E0 or L1G_E0 off.

## 7. Status bits to check (summary)

| When | Register | Required | Fail on |
|---|---|---|---|
| after soft reset | 0x00 | 0x2418 | other |
| after reset | 0x04 | 0x9303 | other (the reset did not take) |
| survey | 0x76 | bit 15 = 1 (trim locked) | 0: skip this amp |
| PWDN = 0 | 0x01 | CLKS 4 + PLLS 0 within 20 ms (+ CCO mode-2 retry) | NOCLKS 5 = no BCLK/WS (expected in stage 2c) |
| AMPPD = 0 | 0x01 | BSTS 9 + CLKS 4 + PLLS 0 | UVLS 14, BSTOCS 11, OCDS 3, OTHS 1 |
| any time | 0x02 | 0 | UVLI 14, BSTOCI 11, OCDI 3, OTHI 1: stop the amp |

## 8. The board's I2S format and DAI

| Item | Value | Source |
|---|---|---|
| DAI | **Primary MI2S, not TDM** | DT canoe_snd `qcom,mi2s-audio-intf = <1>`, `qcom,tdm-audio-intf = <0>`, `qcom,pri-mi2s-gpios`; resourcemanager PAL_DEVICE_OUT_SPEAKER `back_end_name MI2S-LPAIF-RX-PRIMARY`; amp 0x07 SLOT_NUM 0 = I2S mode |
| Speaker RX | 48 kHz, **2 channels, 32-bit slots**; endpoint format S24_LE (24 bits in a 32-bit container) | resourcemanager:801-826; amp 0x06 = 0x24e8 decodes (aw88261 layout, inferred) to SR 8 = 48 kHz, BCK 10 = 64 fs, FS 11 = 32-bit, MD 00 = I2S Philips, CHSEL 01 |
| V/I feedback TX | MI2S-LPAIF-TX-PRIMARY, 48 kHz, 2 ch, 32-bit | resourcemanager:641-646 (PAL_DEVICE_IN_VI_FEEDBACK) |
| Clocking | SoC is master (`qcom,msm-mi2s-master <1...>`), WS internal. **BCLK = 48000 x 2 x 32 = 3.072 MHz** (PRM clock id 0x100 PRI_MI2S_IBIT, attribute couple-no 1) | DT; WujiAudioReach.h |
| Channels | amp 0x34 (sound-channel 0) = **left / slot 0**; amp 0x37 (sound-channel 1) = **right / slot 1** | acf 0x07: 0x8000 vs 0x8111 (RXL_SLOTVLD 0 vs 1 in the aw88261 layout, inferred); CHSEL = left on both |
| Pins | GPIO 122 i2s0_sck, 125 i2s0_ws, 123 i2s0_data0 (SD0), 124 i2s0_data1 (SD1). All TLMM function 1, active **8 mA, no pull**: ctl = 1<<2 \| 3<<6 = **0xC4**. Sleep = GPIO, 2 mA, pull-down, input (0x1) | wuji.dts:5136-5290 i2s0_* and pri_mi2s_pinctrl; pinctrl-kaanapali.c:1630-1633 |

**Open item: which data line carries RX.** The ACDB holds the answer, but it is not parsed.
- Byte search for PARAM_ID_I2S_INTF_CFG payloads `{lpaif 0, intf 0 (primary), sd, ws_src 1}`:
  - sd = 1 (**SD0**): 3 hits (0x6e57c, 0x70eb6, 0x736c6);
  - sd = 2 (**SD1**): 1 hit, at 0x1e13f2. This one comes right after a HW_EP_MF of 48000 / 32-bit / 2 ch and right before the
    embedded Awinic SKTune blob.
- The ACDB has two I2S sink IIDs (0x4a63, 0x493a) and two I2S source IIDs (0x4a77, 0x469e).
- **Working assumption: RX on SD0 (GPIO 123), V/I feedback on SD1 (GPIO 124).** That is the usual QRD wiring and what
  WujiAudio.cpp:557 already uses. If PLLS sets but there is silence, the next step is to swap to SD1 (WAR_I2S_SD1).
- Neither choice can damage anything **while amp TX stays off**.
- Resolving it properly needs an ACDB walk: graph key vector for speaker -> I2S sink IID -> its 0x08001019 payload. An alternative
  is Android `agmplay` with the speaker KVs while probing the line.

## 9. Corrections to b5 and to the code comments

- **b5 §2** listed "PLLCTRL 0x51-0x53" and a TX bit 9. Those were aw88166 facts, which are wrong here. For 0x2418:
  - 0x51-0x53 are acf-loaded (0x52 is NGCTRL3);
  - TX is **0x08 bit 5**;
  - there are no separate PLL registers to program. The PLL locks to BCLK, with CCO_MUX 0x25 bit 13 as the only knob.
- **The WujiAudioAmp.c header (lines 23-24)** says 0x40 and up hold "the DSP memory window of the DSP variants, test, trim and
  efuse". For 0x2418 that is wrong: 0x40-0x63 are boost, noise gate, BOP and DSM settings that the acf loads, and without them the
  amp runs on reset defaults. The `parse()` window `reg > 0x03 && reg < 0x40` (line 214) must go.
- **The b5 §2 sysfs dump request** is no longer needed to build the sequence. An Android `cat /sys/bus/i2c/devices/4-0034/reg`
  during playback remains a nice-to-have check: it should show 0x04 = 0x5240, 0x08 = 0x2460 and 0x05 = 0xc021.
- **b5's "pid 0x2418 inferred from function names"** is now confirmed on hardware (apfs-121) and named (AW88480).

## 10. Risks

- **Provenance.**
  - The driver source and the acf come from a community GitHub org. The acf is a vendor blob extracted from stock firmware, and its
    content is self-consistent: the checksums pass, chip 0x2418 matches, and the 0x75 offset matches Android's log of "64".
  - Confirm the device copy's sha256 once Android is up.
  - Record it in proprietary-files.txt as `vendor/firmware/aw882xx_acf.bin`, staged via firmware_tools, never committed.
- **Undocumented acf registers** (0x70-0x75, 0x80-0x89, 0x30). Write them only as Android does: the whole list, after a soft
  reset, in file order.
- **Bit meanings marked "inferred"** (the aw88261 layout for 0x06/0x07, the 0x08 bit 3 role) are not needed to program the part:
  the values are copied verbatim. They only matter for reading the format (48 kHz / 32-bit / I2S / slot 0 and 1), and the
  resourcemanager and DT confirm that format independently.
- **No speaker protection without the ADSP Awinic module.**
  - Use the first-tone volume of §5 step 1a (0x05 = 0xc121) and a -24 dBFS tone for 1 s.
  - Gate on battery above 30 %.
  - Keep TX off.
- **Ordering:** load the configuration before any AMPPD = 0, because the reset volume is 0 dB.
- **Text size:** 2a + 2b + 2c plus the acf parser is about 1-1.5 KB of __TEXT. The strings go in __DATA_CONST. The survey diff
  logging is the part to trim if space is tight.

## Critic

Checked against: lnv/aw/*.c,*.h (aw882xx_device.c start/stop/value_check/pll/sysst, aw882xx_init.c cmm + pid 2418, aw882xx.c
start_pa/mute/parse_dt, aw882xx_monitor.c), an independent acf parser (crit-b6amp2/chk.py, written separately from awtools), the
Android DT in captures/wuji-gpu/wuji.dts:24300-24345 and 29734-29806, lnv/cfg resourcemanager + mixer_paths, upstream aw88261.h,
WujiAudioAmp.c in the worktree, apfs-121 console 2254-2256 and apfs-111 android-dmesg. Nothing was edited except this note.

### Verified correct
- Chip: acf DDE dev_name "aw88480", chip_id 0x2418, multibin chip_type "AW88480"; 6 DDEs (Music/Receiver/Monitor x ch 0/1) at the
  stated offsets; all multibin and sub-bin byte-sum checksums pass; sub-bin 0 count 106 == (428-4)/4; no duplicate registers; last
  14 regs 0x72-0x75, 0x80-0x89. Values 03 ffff, 04 d240, 05 c021, 06 24e8, 07 8000/8111, 08 2460/2468, 25 a301, 3a 1818, 42 89a0,
  52 0891, 75 0020 all match. sha256 matches.
- Load masks: cmm sets pwd/amppd/mute/uls_hmute on 0x04 and int mask 0x03 -> 0xffff; pid 2418 moves txen to 0x08 bit 5. So
  0xd343 / 0x2440 / 0x2448 are right. wr_desc, vcalb, profctrl, bstctrl are AW_REG_NONE for 2418 (no extra writes, no skipped reg).
- Start/stop order, 2 ms / 1 ms waits, PLL check = CLKS|PLLS (AW_IIS_CHECK), mode-2 via 0x25 bit 13 (acf has it set = bypass),
  sysst check 0x0211 because 0x52 bit 0 = 1, dither 0x25 bit 15, CCO_MUX override to 0x25, VBAT 0x20 / range 6065, REG_MAX 0x80.
- 0x06 = 0x24e8 decodes with aw88261 encodings to SR 8 (48k), BCK 2 (64 fs), FS 3 (32 bit), MD 0 (Philips), CHSEL 1 (left).
- DT: both nodes aw-cali-mode "none", sync-load 1, sound-channel 0/1, reset GPIO 114/69, no fade-flag, no sync-flag, no dc-flag,
  no spin-mode, no mute-sync. canoe_snd mi2s-audio-intf 1 / tdm 0, msm-mi2s-master 1; pri_mi2s_pinctrl -> TLMM gpio122-125
  i2s0_* active 8 mA bias-disable, sleep gpio/2 mA/pull-down/input. resourcemanager OUT_SPEAKER = MI2S-LPAIF-RX-PRIMARY 48k/2ch/32,
  speaker_protection_enabled 1, IN_VI_FEEDBACK = MI2S-LPAIF-TX-PRIMARY. mixer "speaker" path = Music/Music/Enable/Enable.
- Worktree code claims (WujiAudioAmp.c header, `reg > 0x03 && reg < 0x40` filter, power_up shape; WujiAudio.cpp:557 SD0) are as stated.

### Refuted or corrected
- **C1 (wrong): "sync-load = 1, so every start soft-resets and reloads."** `force` in aw882xx_dev_reg_update is `phase_sync`, which
  comes from DT **`sync-flag`** (aw882xx.c parse_dt), absent on wuji -> phase_sync = 0. `sync-load` only makes request_firmware
  synchronous (aw882xx_load_fw). On wuji Android loads once at init (soft reset + load + stop) and each start reloads only on a
  profile change. Our reload-per-start is a harmless, more defensive deviation (state after reload == Android's idle state), but it
  is not "Android parity"; say so in the code comment. Keep it (it also covers rail loss across sleep).
- **C2 (overstated): "reset volume 0 dB = the loudest, so load first."** VOL 0 vs the acf's 0x021 is only 33 x 0.094 = 3.1 dB.
  The real reason the full list must precede AMPPD = 0 is the boost/BOP/DSM block (0x40-0x63, BST_IPEAK 0x42, BOP_EN 0x04 bit 12):
  running the boost on unknown reset defaults is the unquantified risk, not 3 dB of gain. Ordering conclusion unchanged.
- **C3 (wrong premise): "monitor ... go to the ADSP Awinic module."** The kernel monitor (VBAT/temp table -> 0x42 ipeak and 0x05
  gain) exists, but aw882xx_monitor_start returns early when SYSCTRL BOP_EN is set, and the acf's 0x04 = 0xd240 has bit 12 set.
  So on Android the in-chip brown-out protection is the VBAT protection and the register monitor never runs. Parity for us = keep
  0x04 bit 12 exactly as loaded; never clear BOP_EN. Thermal/excursion protection is SKTune in the ADSP (absent for us).
- **C4 (weak evidence): the 0x75 "vol offset 64" cross-check.** The driver reads 0x75 back after the acf wrote 0x0020 into it, so
  any acf that writes 0x20 there matches. It shows consistency, not provenance. The device sha256 (plan step 1) is the only real
  provenance check; do not drop it.
- **C5: Android stop timing.** aw882xx_dev_mute(true) already sleeps 5 ms after HMUTE, then device_stop sleeps 5 ms more: 10 ms
  between HMUTE and TX off, not 5. Harmless; copy 10 ms.
- **C6: "never below 0x021" is not a protection rule.** Without SKTune there is no excursion, temperature or DC limiting at all
  (Android's DC detect is also ADSP-side: aw882xx_dev_dc_status -> aw882xx_dsp_get_dc_status, and dc-flag is absent anyway).

### Hardware risks the plan missed or under-specified (speaker / board)
- **H1 floating DATAI -> loud noise.** If the SoC drives the wrong SD line, the amps' DATAI sits on a pad that is muxed to i2s0_data
  with bias-disable, i.e. floating. A floating serial input clocked at 3.072 MHz can decode as random full-scale words = broadband
  noise at full gain. Mitigation (cheap, keeps the "try SD0 then SD1" idea safe): mux **only the candidate RX data pin** to function 1;
  leave the other data pin in Android's own sleep config (GPIO, input, pull-down, 2 mA). Wrong guess then gives zeros = silence.
- **H2 contention on the wrong line.** "TX off => DATAO is Hi-Z" is an assumption; 0x08 bit 3 (0x2460 vs 0x2468) may be exactly a
  Hi-Z/drive-0 or slot-drive select. For the first tone set the driven data pad to 2 mA (ctl 0x04: func 1, drive 0, no pull) instead
  of 0xC4; 3.072 MHz on a short trace is fine at 2 mA and it bounds any fight current. Move the ACDB walk ahead of stage 5.
- **H3 DC.** Tone must be DC-free: integer cycles per period buffer, 1 kHz (not < 500 Hz: micro-speaker excursion with no SKTune),
  10 ms fade in/out in the samples. Unmute (HMUTE = 0) only while the graph already streams zeros; on any graph error / DMA stop
  path, HMUTE = 1 then AMPPD = 1 **before** stopping the graph (an underrunning MI2S can repeat the last word = DC).
- **H4 partial load.** If any of the 106 writes fails, abort without PWDN = 0 (boost would run half-configured). The soft-reset
  write 0x55aa is the exception: Android ignores its return (aw_dev_soft_reset); the chip may NACK while resetting, so judge it by
  the 0x00/0x04 re-read, not by the write status.
- **H5 hard cap until SKTune exists.** Code-level floor VOL >= 0x0a1 (12 dB below the acf) for all playback, first tone 0xc121 +
  -24 dBFS, <= 1 s, and an auto-mute after a fixed time in bring-up builds. After the tone, read 0x01/0x02 (UVLI/BSTOCI/OCDI/OTHI)
  and 0x21 TEMP and log them; any of those set = stop and do not retry in the same boot.
- **H6 thermal.** OTHS is only checked at start in Android; with no ADSP module, poll SYSST/SYSINT at least once per 100 ms while
  unmuted (cheap I2C read) and mute on OTHS/OCDS/BSTOCS/UVLS.

### Smaller notes
- 2b read-back: gate only on 0x04-0x08, 0x25, 0x42, 0x52 matching; 0x2f/0x30/0x70-0x75 (test/efuse control) may read differently,
  log them only. 0x75 should read 0x0020 (matches Android's 64).
- 2b step 3: gate on (0x04 & 0x0103) == 0x0103 (PWDN, AMPPD, HMUTE set) and log the exact value; exact 0x9303 is likely but a
  soft reset might not equal a pin reset bit-for-bit.
- 2c: VBAT at 0x20 may read 0 with no clock (ADC likely clocked from the PLL/oscillator) - not a fault. 2c is within Android's own
  failure path and low-risk; keep it optional.
- 0x76 bit 15 gate: Android only logs it. If **both** amps read 0, suspect the bit meaning, stop and re-evaluate rather than
  "skip the amp".

### Corrected order (by evidence and risk)
1. Lead (Android up, read-only): `sha256sum /vendor/firmware/aw882xx_acf.bin` == 8db79c0e...956a1; stage via proprietary-files.txt.
2. Parser + loader in WujiAudioAmp.c (abort on any write error except the 0x55aa write; drop the 0x04-0x3f filter; header fixed).
3. One look boot: 2a survey, 2b load + gated read-back, optional 2c.
4. Offline, no boot: ACDB walk for the speaker graph's I2S sink -> sd_line (resolve SD0/SD1 before any clocked test).
5. ADSP PRI MI2S graph 48k/2ch/32, SoC master, 3.072 MHz; mux SCK/WS + only the chosen data pin (2 mA for the first run), other
   data pin left in sleep config; amp TX stays off.
6. Stage 5 power_up with caps (H3-H6), BOP_EN untouched, Android stop order with 10 ms mute wait.
7. Only after audible, clean tone on both amps: consider TX enable + VI feedback (needs the SD map and a TX graph).
8. Records (porting.toml: AW88480/0x2418, reset defaults from 2a, acf sha256, I2S format, C1/C3 facts).
