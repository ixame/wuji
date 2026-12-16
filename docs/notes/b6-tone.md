# b6 tone: kernel side, as implemented (one tone boot, wuji-f 0x42204af)

Worktree ~/code/unixnu/wuji-align (align/official HEAD 3dd3730). Nothing was built as a whole, booted, adb'd or committed.
Originals are in <scratchpad>/b6-orig/tone/ (porting.toml there already holds the stage group's
uncommitted edits; mine are on top).

Changed: package/WujiAudioAmp.c, package/WujiAudio.cpp, package/WujiAudio.h, package/WujiAudioI2c.c, package/WujiAudioReach.h
(comment), board.toml (wuji-f), porting.toml (audio configuration + procedure lines).
Not touched: WujiAudioPas.c, WujiAudioReach.c, GeniI2c.c, scripts/stage-audio-firmware.py, firmware/audio/manifest.json,
proprietary-files.txt (the stage group's).

## wuji-f for the tone boot: 0x42204af

| bit | meaning | 0x2600af | 0x42204af |
|---|---|---|---|
| 0x1 | USB console | on | on |
| 0x2 + 0x20000 | Wi-Fi + official stack | on | on |
| 0x4 | audio | on | on |
| 0x8 + 0x200000 | display 120 / panel 120 Hz | on | on |
| 0x20 | panel standby | on | on |
| 0x80 | Bluetooth | on | on |
| 0x40000 | audio look (read-only) | **on** | **off** (look returns before the ADSP) |
| 0x400 | audio tone | off | **on** |
| 0x4000000 | 32-bit I2S slots (3.072 MHz) | off | **on** (board format: resourcemanager 48 kHz 2 x 32; amp 0x06 = 0x24e8) |

0x2600af & ~0x40000 | 0x400 | 0x4000000 = 0x42204af. Command line 978 -> 979 of 1000 (one character), no new argument, no new bit.
Back to look mode: 0x2600af. Comment above kernel_args in board.toml says so.

## What the code does (the corrected plans)

### WujiAudioAmp.c
- Probe: the b5 id ladder (rungs B-D) is gone; one read of 0x00 per amp on the bus as opened (apfs-121 rung A). An amp counts as
  present only if it reads 0x2418.
- Scripts: firmware/audio/aw882xx-34.txt / -37.txt (stage-audio-firmware.py output, device acf adb968a5...). parse() window
  **0x03-0x7f** (96 of the 106 pairs; 0x80-0x89 are zeros past REG_MAX). No "[idle]" section any more. Fail closed: no 0x04 or 0x05
  in a script = that amp is never powered.
- Phases (`wuji_audio_amp_power(phase)`, WujiAudio.h WUJI_AMP_*), each only on amps the previous phase left:
  - **LOAD** (no clock needed, before SMMU/graphs): 0x00 = 0x55aa (status ignored, Android parity), 2 ms, re-read 0x00 == 0x2418 and
    0x04 has HMUTE|AMPPD|PWDN, else stop. Script in file order with the load masks enforced again in code (0x03 = ffff; 0x04 |= 8103 with
    **BOP_EN copied from the chip**; 0x05 VOL = 1023 mute; 0x08 TX bit cleared). Any write error = stop before PWDN = 0.
    Then every written register read back; a difference in the checked bits (0x04: 9103, 0x05-0x08, 0x25: a000, 0x42, 0x52) = stop.
  - **Never written**: 0x00 except 0x55aa, 0x01/0x02, test/trim/efuse 0x2d-0x30, 0x39, 0x6f-0x7f. The acf's 0x2f, 0x30, 0x70-0x75
    are only read and compared ("N test/trim kept" in the log).
  - **ON** (I2S running, zeros streaming): dither off, PWDN = 0, 2 ms, CLKS|PLLS (10 x 2 ms; CCO_MUX divided-mode retry exactly as
    aw_dev_mode2_pll_check), AMPPD = 0, 1 ms, BSTS|CLKS|PLLS (10 x 2 ms). Any UVLS/BSTOCS/OCDS/OTHS during either poll aborts. Abort =
    read SYSINT, AMPPD = 1, PWDN = 1. TX never enabled. Still ULS_HMUTE + HMUTE.
  - **UNMUTE** (zeros streaming): status re-check, ULS_HMUTE = 0, dither back (if the acf had it), HMUTE = 0, VOL ramp 1023 -> target in
    steps of 64, 1 ms apart, SYSINT read twice. Target VOL = script VOL + 0x80 (12 dB below the acf), never below **0x0a1** (code floor).
  - **DOWN**: all on amps: ULS_HMUTE|HMUTE (fallback: write the idle SYSCTRL), **10 ms**, TX off, 1 ms, AMPPD, PWDN; log SYSST/SYSINT.
- `wuji_audio_amp_check()`: SYSST + SYSINT of every on amp; fault bits 0x480a or an I2C error = bit set.

### WujiAudio.cpp
- openGraphs: `{WAR_I2S_PRIMARY, WAR_I2S_SD1, WAR_WS_INTERNAL}` (ACDB speaker sink sd_line 2).
- Pins (tone path only): 123 (SD0, amps' DATAO) set to Android sleep (GPIO in, pull-down, 2 mA: ctl 0x1); 122/125 function 1, 8 mA
  (0xc4); **124 function 1, 2 mA (0x04)**. All back to sleep after the graph close.
- Tone: 1 kHz (48 samples/cycle, 10 whole cycles per 480-frame period), peak 2048 = -24.08 dBFS, quarter-wave table (13 entries,
  replaces sheng's 64-entry kSine), 100 periods = exactly 1 s, first period ramps up, last ramps down (10 ms each). Stereo, both channels.
- Order: once-per-boot guard (tone starts == 0) and battery gate (native_battery_stats[0] == 4 published and [1] >= 30, else
  "tone skipped" + the silent graph check) -> amp scripts + LOAD (else silent graph check) -> SMMU -> buffer -> pins -> PRM 3.072 MHz ->
  graphs open (SD1) -> map -> prepare/start -> 100 ms zeros (at least one returned) -> ON -> 60 ms zeros (a period sent in that window
  returned) -> all 8 slots queued with zeros (80 ms) -> UNMUTE (all on amps or none; stops at the first failure) -> tone 1 s + 120 ms
  zeros -> DOWN -> graph STOP -> (DOWN again, no-op) -> CLOSE -> PRM release -> pins sleep.
- play(): amp check on entry and every 50 ms while any amp is on (each step between two checks bounded: one write of at most 30 ms
  while an amp is on, or a 20 ms answer wait); returns false at once on a fault, a write not sent, a refused write, or no
  buffer back for 200 ms; the caller then mutes (DOWN) before the graph stops. Every path after ON reaches the DOWN before STOP.

### WujiAudioI2c.c
- Rungs B-D (wuji_audio_i2c_rung), the SCL pad sampler (wuji_audio_i2c_sample_scl and the sampling transfer loop), the 100 kHz and
  I2C-pull defines and WaBus.level/sample are deleted.

## Size (each file compiled alone with the build's flags, -Werror, SDKROOT = iPhoneOS SDK)

| File | __text | __DATA_CONST | __DATA (bss/common) |
|---|---|---|---|
| WujiAudio.o | 13396 -> 14260 | 1740 -> 1818 | 12 + 352 (no change) |
| WujiAudioAmp.o | 5464 -> 9404 | 622 -> 845 | 24 (no change) |
| WujiAudioI2c.o | 5816 -> 4488 | 1470 -> 1227 | 8 (no change) |
| total | 24676 -> 28152 (+3476) | 3832 -> 3890 (+58) | no change |

No __TEXT,__cstring/__const/__literal in any object (strings via WA_STR / WUJI_LOG in __DATA_CONST). kcroom on the last built
kernel.json: TEXT_EXEC room 0xbb0000 vs 0xb9c000 used (80 KiB), DATA room 0x1e8000 vs 0x1d0000. The text grew more than the plan's
estimate (load + verify + CCO retry + polling + logs); the deleted ladder/sampler gave back 1.3 KB.

## Host simulation (b6-tone-host/mock.c, mock AW88480 + the generated scripts)
Normal: load 96 regs, 0 read-back differences, 04=d343 05=c3ff 08=2440 42=81a0; ON 04=d340, 25=2301; UNMUTE 04=5240, 05=c0a1, 25=a301;
OTHS injected -> check 0x3; DOWN 04=d343 08=2440; second DOWN no-op. No clock: CCO retry, PWDN back, 04=d343, UNMUTE skipped. Write
failure at 0x42: LOAD stops, 04=d343, ON skipped. The mock aborts on any write to 0x00 (other than 55aa), 0x01/0x02, test/efuse regs,
a BOP_EN change, TXEN, or VOL < 0x0a1 while unmuted: none happened.

## Expected log (tone boot, wuji-f 0x42204af), in order

```
audio: next: SMEM 0x81d00000 + 0x200000 (survey ...)
audio: adsp survey items 0x30c sk 0xffffffff ours 0 theirs 0
audio amp 0x34: next: TLMM reset pin GPIO 114 (read) ... reset GPIO 114 control ... ; same for 0x37 / GPIO 69
audio: VRM L12B_E0 ... 1800 mV on -> 0 ; audio: VRM L1G_E0 ... 1200 mV on -> 0
audio i2c: ... SE4 FIFO mode: config ...
audio amp 0x34: id 0x2418 (AW88480: 0x2418) sysst 0000 sysctrl 0x9303 sysctrl2 0x8000 (0)      (same for 0x37)
audio: amplifiers answering 0x3
audio: next: TCSR mutex ... ; audio: adsp slave-kernel 0 at attach (not ready)
audio: next: SCM PAS calls (TrustZone), LP0 vote, AOSS load_state ; BCM/ARC/QMP lines ; audio: adsp_dtb.mdt: ... ; audio: adsp.mdt: ...
audio: pas 36 ... auth_and_reset -> a0 0 ; audio: pas 1 ... auth_and_reset -> a0 0
audio: adsp slave-kernel 0x2 (changed 0x2)  (or 0x6 with handover)
audio: adsp started, slave-kernel 0x.. after ~400-700 ms
audio: adsp GLINK version agreed after N ms
audio: channel adsp_apps up
audio: SPF ready after N ms
audio amp 0x34: script aw882xx-34.txt: 0, 96 registers, vol 0xa1 (script 0x21)                   (same for 0x37)
audio amp 0x34: load: chip 0x2418 sysctrl 0x9303; 96 registers, K test/trim kept (0x.. is 0x....), 0 read back differ (...): 0
audio amp 0x37: load: ... : 0
audio: amplifiers loaded 0x3 (scripts 0x3)
audio: next: apps SMMU 0x15000000 ... ; audio: smmu sCR0=... NSMR n
audio: next: SMR i = sid 0x1001 mask 0x80 -> S2CR ... ; audio: next: SMR j = sid 0x1041 mask 0x20 -> S2CR ...
audio: next: buffer 0xaf000000 + 0x10000 (low DRAM, Device mapping)
audio: GPIO 123 control .. -> 0x1 ; GPIO 122 -> 0xc4 ; GPIO 125 -> 0xc4 ; GPIO 124 -> 0x4
audio: PRM votes and 3072000 Hz bit clock -> 0
audio amp 0x34: on (muted): sysst 0x0211 or 0x0311 (BSTS|CLKS|PLLS[+SWS]) sysint ..../0000, CCO_MUX retry 0: 0   (same for 0x37)
audio amp 0x34: unmuted: sysctrl 0x5240 vol 0xa1 sysst 0x..11 sysint 0000: 0                     (same for 0x37)
audio: amplifiers on 0x3 unmuted 0x3 (zeros returned N, window from M; N > M): playing
   <- audible: 1 s, 1 kHz, both speakers, soft start/end ->
audio amp 0x34: down: sysctrl 0xd343 sysst 0000 sysint 0000 (0)                                  (same for 0x37)
audio: tone done: sent ~135 returned ~130 status 0
audio: GPIO 123 ... -> 0x1 ; GPIO 122/125/124 ... -> 0x1  (sleep)
BootLog [audio] st=70 ... lock=3 ... starts=1
```

## Reading the boot

| Shows | Meaning | Next |
|---|---|---|
| `tone skipped: battery P% (state S)` | battery < 30 % or not published (state != 4) | charge; or the battery service did not publish before SPF ready |
| `script ...: 2` / `amplifiers loaded 0` | scripts not staged in the Data addon | run stage-audio-firmware.py + addon-add-dir.py |
| `load: chip ... : 19` (ENODEV) | soft reset re-read wrong (id or SYSCTRL lacks PD/mutes) | look at the printed chip/sysctrl |
| `load: ... read back differ (0x.. got, wrote ..): 5` (EIO) | a checked register did not take | the register named; write gate or read-only bits |
| `K test/trim kept (0xRR is ...)` with K > 0 | the chip's reset value differs from the acf in a test/efuse register we refuse to write | judge offline whether to replay it (Android does) |
| `on (muted): sysst 0x0020 ... CCO_MUX retry 1: 60` | NOCLKS: no BCK/WS at the amps | PRM clock result, pins 122/125 mux |
| `on (muted): sysst 0x0011 ...: 60` | PLL ok, no BSTS (boost) | boost/VBAT; dump 0x40-0x63 |
| `on ...: 14` (EFAULT) | a fault bit during power-on | read the sysst bits (UVLS 14, BSTOCS 11, OCDS 3, OTHS 1) |
| `fault: sysst ... sysint ...` during play | amp fault -> muted at once, `tone stopped` | do not retry this boot |
| `no buffer back for 200 ms` / `write not sent` / `refused` | DSP stream stalled -> muted | graph/GPR side |
| `playing`, all lines clean, silent | VOL, slot (0x07), or HMUTE read-back | Android `reg` dump while playing (expects 04 = 5240, 05 = c021, 08 = 2460) |

## Gaps / judgement calls
- The acf's test/efuse-class writes (0x2f, 0x30, 0x70-0x75) are not replayed (safety rule wins over Android parity); the log counts
  where the chip differs. If K > 0 and the amp misbehaves, that is the first suspect.
- 0x80-0x89 (zeros past REG_MAX) are not written (parse window 0x03-0x7f as asked).
- No look-mode 0x00-0x7f survey dump (plan K5/2a) was added; the load's read-back diff covers the written registers.
- First-tone VOL is the floor itself (acf + 0x80 = 0x0a1, -12 dB), not the amp2 plan's 0xc121 (-24 dB) option.
- The 100 ms pre-roll may underrun while ON runs I2C (~30-60 ms); the stream is zeros and the amps are muted then.
- stage-audio-firmware.py's porting.toml text still says "106 registers 0x03-0x89"; the kernel takes 96 (0x03-0x7f).
- The DSP route itself (PAS, GLINK, SPF, SMMU S2CR, PRM) is the existing never-run code, reused unchanged.

## Independent safety review (applied in place)
- play(): the first amp check now runs on entry (it waited 50 ms before, and the GLINK send could block 2 s per write while unmuted);
  writes time out after 30 ms while an amp is on; answer waits are 20 ms. Worst gap between two status reads ~80 ms.
- "Zeros stream" is checked, not assumed: ON needs a returned zero period from play(100); UNMUTE needs a period sent in play(60)
  to come back (g->done > g->next at its start), then all 8 slots are queued with zeros (80 ms) so the ~16 ms/amp unmute does not
  run into an underrun. A dead or wedged DSP stream now means no unmute (DOWN), not an unmute into unknown I2S data.
- power_on clears SYSINT (read twice, Android's aw882xx_dev_clear_int_status) and logs it, so the entry check sees only new latches.
- wuji_audio_amp_power(UNMUTE) stops at the first amp that fails (the other never unmutes); the caller's DOWN mutes both.
- parse() skips "#" lines (a comment holding "0x.." could otherwise have become a register write).
- Tail 80 -> 120 ms (the last tone period is returned ~40 ms before the end otherwise).
- Size after review: WujiAudio.o __text 14308, WujiAudioAmp.o 9572, WujiAudioI2c.o 4488 (total 28368, +3692 vs 24676);
  __DATA_CONST 1854 + 864 + 1227; no __bss/__common change. Host mock (rv-tone/host) re-run incl. an unmute-failure case.
