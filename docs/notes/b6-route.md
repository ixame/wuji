# b6 route: shortest path to the first audible tone on wuji (read-only plan)

Worktree ~/code/unixnu/wuji-align. Nothing in it was edited, built or booted, and no adb was run.

Inputs:
- captures/apfs-121-b5-1/console-wuji.txt:2172-2257;
- package/WujiAudio{.cpp,.h,Amp.c,I2c.c,Pas.c,Reach.c/.h}, porting.toml (audio area), firmware/adsp/manifest.json;
- captures/wuji-gpu/wuji.dts (aw882xx nodes 24314-24342, i2s0 pins 5136-5280, canoe_snd 29734-29766);
- Android dmesg from apfs-28..111;
- refs: data-a-live docs/AUDIO_SPEAKER.md, UniXNU-sheng AudioProbe.cpp / ShengAudioReach.c;
- web: upstream Linux aw88081.h / aw88081.c, and the Awinic downstream aw882xx_pid_2113_reg.h (github dianjixz/aw882xx, saved in
  scratchpad/b6-aw/src).

## 0. What apfs-121 settled, and what 0x2418 is (and is not)

- With the rails voted, the reset pulse done and rung A, both amps answer: id 0x2418, SYSST 0, SYSCTRL 0x9303, SYSCTRL2 0x8000. SCL
  toggles on the pad (94 edges).
  - The I2C bus, reset GPIOs and rails are done.
  - Stage 1b and rungs B to D are now dead code for this board and can be dropped later to save text.
- **No capture has Android amp data.** There is no aw882xx.ko, no aw882xx_acf.bin, no reg dump, no mixer_paths, no
  backend_conf and no ACDB. captures/wuji-fw has only adsp + bt. The Android dmesg has only runtime kcontrol lines:
  - `aw_pid_2418_get_voltage_offset 64`;
  - `aw882xx_tx_enable 1` and `rx_enable 1`;
  - `algo_auth_tlv_rw`, `get_copp_en`;
  - monitor 1000 ms.
- **Family.** No public source names pid 0x2418. Upstream has 0x2049 aw88395, 0x2183 aw88399, 0x2066 aw88166, 0x2116 aw88081
  and 0x2407 aw88083. The downstream aw882xx tree carries pid_1852/2013/2032/2055/2071/2113 headers only. So 0x2418 is a newer
  member of the downstream "aw882xx" driver family (`compatible = "awinic,aw882xx_smartpa"`). What the evidence does show:
  - **There is no on-chip DSP.** The aw882xx family runs its protection algorithm in the host ADSP. That is what
    `algo_auth_tlv_rw`, `get_copp_en` and `tx_enable` (I/V feedback over I2S TX) mean. So judge D9's "AW882xx has an on-chip DSP
    configured by the acf" is wrong for this part: its acf is register profiles plus ADSP-algorithm parameters. A register replay
    or a default power-up is enough for the amp itself.
  - **The SYSCTRL reset value 0x9303 does not match the pid_2113 layout** (2113 default 0x3343: SPK_GAIN 3 at bits 13:12, I2SEN at
    bit 6). It does fit the AW88083 lineage (0x2407, a numeric neighbour):
    - bits 15:14 = 0b10 = `AW88083_I2C_WEN_ENABLE` (2 << 14);
    - bit 8 HMUTE = 1, bit 2 PLL_PD = 0, bit 1 AMPPD = 1, bit 0 PWDN = 1.
    - Bits 12 and 9 are unknown.
    - **Rule this gives:** every SYSCTRL write must be a read-modify-write that keeps bits 15:14, as the upstream aw88083 driver
      forces I2C_WEN into every SYSCTRL write. Verify every write by reading it back: a write-enable gate would drop writes silently.
  - **Common family facts** (2113 header, aw88081.h, aw88261):
    - SYSST: PLLS bit 0, OTHS 1, OCDS 3, CLKS 4, NOCLKS 5, UVLS 14.
    - SYSCTRL: PWDN 0, AMPPD 1, HMUTE 8.
    - I2SCTRL1 0x06. The 2113 default is 0x04E8: I2SSR 8 = 48 kHz, I2SBCK 2 = 64 fs, I2SFS 3 = 32-bit, I2SMD 0 = Philips, CHSEL 1 =
      left.
    - The PLL reference is BCK or WS (SYSCTRL IPLL on 2113). **No internal audio clock source** exists.

## 1. The three options, ranked

| Rank | Option | Effort | Risk | Chance of a tone | Verdict |
|---|---|---|---|---|---|
| **1** | ADSP graph (PAS + GLINK/GPR + APM hand graph + PRM clock -> primary MI2S) | **Low-medium.** All code exists (WujiAudio.cpp 795 lines, Pas 613, Reach 311) and has never run; it needs firmware staging, a no-script amp power-up of about 60 lines, and a register dump | Medium. First SCM/PAS for the ADSP and the first SMMU S2CR writes for SIDs 0x1001/0x1041. Every step logs before it runs, and pandora proved the same SoC | High. Same SoC (pandora) and same hand graph (sheng) both played | **Do this** |
| 2 | Apps-side LPAIF / I2S without the ADSP | High | High | ~0 | **Not feasible.** See §1.2 |
| 3 | Amp-internal tone or sine generator | — | — | 0 | **Does not exist.** See §1.3 |

### 1.1 Option 1 — what wuji has and what is missing

| Piece | wuji state | Missing for the tone |
|---|---|---|
| ADSP firmware on the Data volume `/private/var/ngpu/firmware/qcom/adsp/` | 62 files in captures/wuji-fw/adsp and firmware/adsp/manifest.json. Staged "by hand so far" (porting.toml:502). No build log shows it in the addon | **M1.** A staging step: a copy of scripts/stage-wifi-firmware.py driven by firmware/adsp/manifest.json, prefix firmware/qcom/adsp (judge D3, the official firmware_tools route) |
| PAS start: LP0 BCM, QMP load_state, LCX/LMX 384, PAS 36 then 1, SCM lock + WAITQ | WujiAudioPas.c, never run | None. First run |
| SMP2P 429/443, GLINK 478-480, `adsp_apps`, APM SPF ready | WujiAudio.cpp startSmp2p/startDsp/startGlink/spfReady (AdspProbe shape, the same as the proven WujiSoccp) | Doorbells go unforwarded. WujiSoccp's ipccIrq never calls `wuji_audio_ipcc_doorbell` (grep: only WujiAudio.cpp defines it), so the thread polls at 1/20/250 ms. That is enough for a first tone (pandora was polled too). Leave it |
| SMMU SIDs 0x1001/0x1041 -> copy of the 0xb6 S2CR; 64 KiB at 0xAF000000 | smmuStreams / setupBuffer, never run | None. First run |
| PRM: MACRO + DCODEC votes, PRI_MI2S_IBIT 0x100, attribute COUPLE_NO | prm() | None. DT: mi2s-audio-intf 1, tdm 0, msm-mi2s-master 1, clk-attribute 1, hw-vote 1 |
| Hand graph: SHM EP -> PCM dec -> conv -> I2S sink 0x0700100A, LPAIF 0, primary, SD0 | WujiAudioReach.c (sheng ShengAudioReach + an intf/sd parameter). Sheng plays through the same graph on SM8550 | **M2.** The SD line is unknown: DT has both i2s0_data0 (GPIO 123) and data1 (GPIO 124). The amps run I2S TX (I/V feedback, `tx_enable 1`), so one line is RX to the amps and the other is TX from them. See §2 step 4 |
| Amp power-up | `wuji_audio_amp_power` runs **only with Android scripts** (aw882xx-34/37.txt). None exist, so today's tone path plays into amps held in PWDN/AMPPD/HMUTE: **silence by construction** | **M3.** A script-less default power-up (§2 step 3), plus critic C6: abort if PLL lock is missing, unmute last |
| Amp register knowledge | id, SYSST, SYSCTRL, SYSCTRL2 only | **M4.** A read-only dump of 0x00-0x7f of both amps (log only), to decode I2SCTRL1 0x06-0x08 defaults before trusting them |
| I2S slot width | 16 (1.536 MHz) by default, 32 with WUJI_F_AUDIO_32 | Use **32-bit** (wuji-f 0x4000000). It matches the family reset default (64 fs, 32-bit), pandora's proven 2x32 at 3.072 MHz, and the usual Android MI2S config |

### 1.2 Why Option 2 is not a route
- The LPAIF that serialises primary MI2S has **no apps-side node at all** in Android's own DT.
  - spf_core_platform lists the lpass-cdc macros (rx/tx/va/wsa/wsa2 at 0x6AC0000/0x6B00000/0x7660000/...), the lpass NoCs and
    SoundWire masters.
  - There is no LPAIF reg range. Android itself only reaches the I2S engine through the ADSP (q6 PRM + APM).
  - Even the codec macros are reachable only after the ADSP PRM grants the MACRO/DCODEC HW votes (sheng AudioProbe.cpp:769).
- The bit clock comes from LPASS_AUDIO_CC, which sits behind PRM. Linux's apps-side lpass-cpu covers only sc7180/sc7280 bypass
  firmware. Poking LPASS from HLOS risks an xPU/NoC fault under Gunyah.
- **Workarounds rejected.**
  - QUP2 SE3 on GPIO 122-125: SPI SCLK lands on GPIO 124 (data1), not GPIO 122 (sck), and GENI has no I2S protocol.
  - GPIO bit-banging at 8 kHz x 32 fs: 256 kHz BCK means ~770 k TLMM writes/s on one core with interrupts off. Each pin is a
    separate 4 KiB TLMM page, the jitter is uncontrolled, and the watchdog limits the burst length. At best it shows PLLS, which the
    ADSP route also shows, and it costs new code that ends up thrown away.

### 1.3 Why Option 3 does not exist
- No public Awinic header (downstream pid_2113 with 0x00-0x7f fully mapped; upstream aw88081/aw88083, aw88395/aw88399, aw88166,
  aw88261) has a sine, noise or pattern generator field.
- Only undocumented DBGCTRL 0x14, TM 0x6F and TESTCTRL 0x70/0x71 exist. These are factory test and trim; writing them blind risks
  the efuse/trim state (critic C6: never write above 0x3f).
- The PLL locks only to BCK or WS. With no I2S clock, SYSST shows NOCLKS and the class-D does not start. So the amp cannot make
  sound by itself; it needs Option 1's clocks.

## 2. Concrete steps for Option 1 (one implementation batch, one tone boot)

Gate: **wuji-f 0x4000404** (AUDIO | TONE | 32-bit slots). There is no new bit and no command-line growth. Every stage already logs
before it acts and stops on failure, so a separate silent "graphs accepted" boot (old stage 4) is not needed. The tone path calls
openGraphs itself and reports the refusal the same way.

1. **Stage the ADSP firmware (M1, host side).**
   - Add scripts/stage-adsp-firmware.py. It is the stage-wifi-firmware.py shape: manifest check (bytes + sha256), output
     OUT/firmware/qcom/adsp/, source $WUJI_ADSP_FW or ~/code/unixnu/captures/wuji-fw/adsp.
   - Add the result to the Data addon with UniXNU's addon-add-dir.py, as Wi-Fi does.
   - Check the image: `firmware/qcom/adsp/adsp.mdt` and adsp_dtb.mdt are present. adsp.b29 and b53 are absent in the capture;
     confirm they are non-loadable segments when mdt_loadable runs (the log shows the skipped ones).
2. **Amp register dump (M4, reads only, WujiAudioAmp.c `wuji_audio_amp_probe`).**
   - After the ids, read 0x00-0x7f of both amps and log them 8 per line: `audio amp 0x34 regs 0x00: ...`. That is 16 lines per amp.
     Strings stay in __DATA_CONST.
   - Read SYSINT 0x02 too: reading it only clears latched interrupts.
   - Log only. This tells whether I2SCTRL1 0x06 is the 48 k / 64 fs / 32-bit / Philips default and which CHSEL each amp has.
   - It runs in look mode and in full mode, so it also comes out of the tone boot before the amps are touched.
3. **Script-less default power-up (M3, WujiAudioAmp.c).** `wuji_audio_amp_power(1)` with no script for amp i:
   1. `c = read(SYSCTRL)`; expect 0x9303.
   2. `write(SYSCTRL, (c | PWDN | AMPPD | HMUTE))`, then read back. A mismatch means gated writes: log it and abort this amp.
   3. Leave I2SCTRL1 and SYSCTRL2 at their reset values. Do not touch 0x40 and up.
   4. Clear PWDN: write (c with PWDN = 0), keeping bits 15:14. Wait 2 ms. If bit 2 (PLL_PD) is set, clear it.
   5. Poll SYSST every 2 ms for up to 50 ms for PLLS (bit 0), and also log CLKS (bit 4) and NOCLKS (bit 5).
      - **No lock: set PWDN | AMPPD | HMUTE again, log `no PLL lock sysst 0x....`, return.** (critic C6)
   6. Clear AMPPD and wait 2 ms. Read SYSST; abort and go back to power-down on UVLS (14), OCDS (3) or OTHS (1).
   7. Clear HMUTE last.
   8. Log the final SYSCTRL/SYSST.
   - Down is the reverse, always: HMUTE = 1, 2 ms, AMPPD = 1, PWDN = 1 (RMW keeping 15:14).
   - In WujiAudio.cpp speaker(): call `wuji_audio_amp_power(1)` whether or not scripts exist, and power down whatever came up.
     Today it is `scripts ? ... : 0`.
4. **SD line (M2).** Two choices:
   - **(a), recommended: cover both lines in one boot.** Use the AudioReach I2S `sd_line_idx` I2S_QUAD01 (5: SD0 + SD1) with a
     4-channel hardware-endpoint format and the tone on all 4 channels.
     - The converter widens 2 -> 4, or the stream is 4-channel: ShengAudioReach's converter takes the output channel count.
     - **Safe only while amp I2S TX stays off.** It does at reset, and step 3 never writes I2SCTRL3; otherwise SoC and amp would both
       drive the TX line.
     - **Verify `I2S_QUAD01 = 5` against Linux qdsp6/audioreach.h before coding.** If the DSP refuses the graph, the log names
       PARAM_I2S_INTF and option (b) follows.
   - **(b): SD0** (today's default). If the PLL locks but there is no sound, the next boot uses SD1 (WAR_I2S_SD1 = 2).
     - PLL lock proves only BCK/WS. The data line shows only as audible sound.
5. **Tone parameters (safety, critic C7).**
   - -24 dBFS for 1 s first, not today's 3 s at -18 dBFS. There is no Awinic protection algorithm in the hand graph.
   - Run it only if the battery is at or above 30 % (WujiBattery already publishes the percentage).
   - 750 Hz is fine.
   - Then raise to -18 dBFS / 3 s once it is heard clean.
6. **Boot: wuji-f 0x4000404, with the usual batch bits.** Expected log ladder:
   1. `audio amp 0x34/0x37 regs ...`
   2. `audio: amplifiers answering 0x3`
   3. `adsp slave-kernel ... at attach (not ready)`
   4. PAS/LP0/ARC lines
   5. `adsp started, slave-kernel 0x.. after ~400-700 ms` (pandora: 434 ms)
   6. `channel adsp_apps up`
   7. `SPF ready after N ms`
   8. `next: SMR ... sid 0x1001` / `0x1041`
   9. `PRM votes and 3072000 Hz bit clock -> 0`
   10. graphs prepared/started
   11. `audio amp 0x34: up: ... sysst 0x..11` (PLLS + CLKS)
   12. `playing; amplifiers up 0x3`
   13. audible tone
   14. `tone done: sent N returned N status 0`
   15. amps down

## 3. Reading the tone boot

| Stops at / shows | Meaning | Next |
|---|---|---|
| `adsp step .. failed: 2` before PAS | firmware not on the Data volume | M1 staging |
| `adsp started ... after 5000 ms` with no ready | the pandora adsp2 symptom (no LP0) or a wrong carveout | check the BCM LP0 line; pandora 0x5580000 vs wuji DT 0x4600000; Device vs WC carveout (judge D4) |
| no `SPF ready` (150 queries) | GPR or intents | pandora: the first query often goes unanswered; check the GLINK intent table size (sheng's 48 entries) |
| `PRM ... -> 0x..8x` | clock refused | try COUPLE_NO 1 -> 0, or the root clock; pandora's TDM numbers do not apply (wuji is MI2S) |
| graph open refused | module or intf parameter | the log names the step; try the plain SD0 graph; the next fallback is pandora's ACDB graph route (board ACDB still not captured) |
| amp `no PLL lock`, NOCLKS = 1 | no BCK/WS at the amps | pins 122/125 mux (func 1, 8 mA) and the PRM clock; an amp format mismatch would still lock |
| PLLS = 1, silent | wrong SD line, slot/CHSEL, or HMUTE/gain | SD1 or QUAD01; compare the dump's 0x06 with the stream format; check that SYSCTRL bit 8 is cleared on read-back |
| SYSST UVLS/OCDS/OTHS after AMPPD = 0 | boost/rail problem | amps back down; check the VBAT/PVDD regs in the dump (2113: 0x21/0x23) |

## 4. What Android data would shorten this (lead's choice; not needed for the first try)
- `cat /sys/bus/i2c/devices/4-0034/reg` and `4-0037/reg` while music plays. This gives I2SCTRL, CHSEL, gain and volume, and
  WujiAudioAmp.c parses it as the replay script.
- `/vendor/etc/backend_conf.xml` (the MI2S-LPAIF-RX-PRIMARY rate/width/channels) and the speaker device's `mixer_paths*.xml`. These
  settle the SD line and the slot width before the boot.
- `find /vendor /odm -iname '*aw882*'` for the acf. Keep it for later tuning; the first tone does not need it.

## 5. Risks to carry
- This is the first ADSP PAS on wuji. It must not overlap another SCM user without the shared lock. The GPU zap runs early, and
  audio starts at ~103 s in the staged thread, so they are apart in time, but the lock path is used.
- The first S2CR writes for 0x1001/0x1041 happen with no lock against other apps-SMMU writers (porting.toml:191). Audio is last in
  the staged thread; keep it that way.
- Never vote L12B_E0 or L1G_E0 off: they are the panel VDDIO and the UFS ref-clk pad (b5).
- The hand graph has no Awinic protection module: keep the tone short and low. If amps run unmuted without the algorithm for long
  periods, the speakers can overheat; the later service path needs the ADSP Awinic module or a hard volume cap.
- QUAD01 is safe only while amp I2S TX is off. A script replay that sets TX enable would make the TX line contended: in QUAD01 mode,
  drop I2SCTRL3 TX bits from any replay.
- Text size: the dump (~16 lines/amp) plus the power-up add ~600-900 B. Compensate by deleting rungs B-D and the SCL sampler, now
  proven unnecessary (apfs-121 rung A).

## Later (unchanged from b5 stages 6-7)
After the first tone:
1. Pandora's ACDB-graph route, if the board ACDB is captured.
2. The official ShengAudioService + HAL plug-in (CoreAudio 19.2 MHz).
3. Amp up/down on IO start/stop, and power-down before halt.
4. IPCC doorbell forwarding from WujiSoccp ipccIrq (judge D2), replacing the 20 ms poll before sustained playback.

## Critic

Checked against the Lenovo vendor aw882xx driver with pid 0x2418 support (scratchpad lnv/aw/, from the GitHub org
Lenovo-SM8850, android_kernel_lenovo_sm8850-modules lenovo/aw882xx). Also checked:
- the wuji vendor blobs from proprietary_vendor_lenovo_wuji: lnv/fw/aw882xx_acf.bin (sha256 8db79c0e...956a1) and
  lnv/acdb/QRD_acdb_cal.acdb;
- android_device_lenovo_wuji configs (lnv/cfg/resourcemanager_canoe_qrd.xml);
- package/WujiAudio.cpp, WujiAudioAmp.c and WujiAudioReach.h, plus porting.toml:502;
- captures/apfs-121-b5-1 console lines 2243-2257 and captures/wuji-fw/adsp/adsp.mdt;
- data-a-live tools/spk_graph.py, used as a library by crit-b6/i2s_sd.py.

Nothing in the repo was edited, built or booted, and no adb was run.

### K1. "No capture has Android amp data" is stale. The driver, the acf and the ACDB now exist (wrong premise)
- **Driver.** lnv/aw/aw882xx_init.c has `aw_pid_2418_dev_init`, and aw882xx_init.h:1507-1700 has the 0x2418 register map.
  - Its SYSCTRL2 says EN_MPD bit 15 defaults to 1. That is exactly the 0x8000 apfs-121 read, so this map is the right one.
- **acf.** aw882xx_acf.bin names the chip **AW88480** (chip 0x2418). It holds:
  - two channels: index 0 = sound-channel 0 = 0x34, index 1 = sound-channel 1 = 0x37 (wuji.dts:24314-24342);
  - profiles Music, Receiver and Monitor.
  - The Music register set is 106 writes per amp, regs 0x03-0x89. crit-b6/aw-34.txt and aw-37.txt hold it, made by
    awtools/gen.py. The two amps differ only at 0x07 (0x8000 vs 0x8111) and 0x08 bit 3.
- **ACDB.** It is in the vendor tree (acdbdata/canoe_qrd/QRD_acdb_cal.acdb), so the "board ACDB not captured" fallback in §3
  is also stale.

### K2. The SYSCTRL decode is wrong: bits 15:14 are not an I2C write gate, and bit 15 must be cleared to hear anything (blocker)
- The vendor common map (aw882xx_init.h, SYSCTRL 0x04), which 0x2418 does not override:
  - PWDN = bit 0, AMPPD = bit 1, RCV_MODE = bit 7, HMUTE = bit 8;
  - BOP_EN = bit 12 (brown-out protection);
  - **ULS_HMUTE = bit 15**.
- Only pid 0x2407 (AW88083) sets `wr_desc` (I2C_WEN). 0x2418 leaves it AW_REG_NONE (init.c:857-870 vs 1003-1080).
- So 0x9303 reads as: ULS_HMUTE, BOP_EN, bit 9, HMUTE, AMPPD and PWDN set.
- `aw882xx_device_start` clears ULS_HMUTE after the SYSST check and before HMUTE (device.c:1004-1005), and stop sets it
  again.
- **What breaks.** The b6 rule "keep bits 15:14" would hold the amp in ULS hard-mute. The log would show PLLS = 1 and no sound,
  and §3 would blame that on the SD line.
- **Two more unknown bits.** The acf play value 0xd240 also sets bits 14 and 6, which are 0 at reset. Their meaning is
  unpublished; on pid 2113, bit 6 is I2SEN. That is another reason a reset-default power-up may stay silent.
- **Correction.** Do not power up from reset defaults. Replay the acf Music set and then follow Android's start sequence (K4).
  Read-back checks are still good, but drop the write-enable rationale and the "clear bit 2 PLL_PD" step: bit 2 is not in
  the 2418 map.

### K3. The SD line is settled offline: speaker RX = SD1 (GPIO 124), amp feedback TX = SD0 (GPIO 123); drop SD0 and QUAD01 (hardware risk)
- crit-b6/i2s_sd.py walks every ACDB graph whose DeviceRX is Speaker (0xa2000001), using spk_graph.Acdb, and decodes
  PARAM_ID_I2S_INTF_CFG (0x08001019) in the device_hw_ep_rx tag data. Results:
  - **All 170 speaker graphs:** I2S sink (module 0x0700100A, miid 0x4a63) has lpaif 0, intf 0 (primary), **sd_line 2 = SD1**,
    ws_src 1 (internal).
  - **Every device_hw_ep_tx entry (0xc0000005), i.e. VI feedback:** I2S source (0x0700100B, miid 0x4a77/0x469e) has primary,
    **sd_line 1 = SD0**.
- resourcemanager_canoe_qrd.xml agrees:
  - PAL_DEVICE_OUT_SPEAKER = MI2S-LPAIF-RX-PRIMARY, 2 ch, 48 kHz, 32-bit, speaker_protection_enabled 1;
  - VI_FEEDBACK = MI2S-LPAIF-TX-PRIMARY, 2 ch, 32-bit.
- **So GPIO 123 is the amps' data output.** Today's openGraphs hard-codes WAR_I2S_SD0 (WujiAudio.cpp:557), so the SoC would
  drive the amps' output net, and option (a) QUAD01 drives it too.
  - The acf enables I2STXEN (0x08 bit 5) for play. The value at reset is not known.
  - Either way, a push-pull fight on GPIO 123 at 8 mA is possible. **Both (a) and (b) as written are wrong.**
- **Fix:** `{WAR_I2S_PRIMARY, WAR_I2S_SD1, WAR_WS_INTERNAL}`, which is a one-token change.
  - Also mux only 122 (SCK), 124 (SD1) and 125 (WS) for the first tone. Leave 123 as a GPIO input until feedback capture
    exists.
- I2S_QUAD01 needs no verification any more, because it is dropped.

### K4. M3 rewritten: the vendor 0x2418 start sequence, not a script-less default (reordered by evidence)
- The format is confirmed against resourcemanager: 48 kHz, 2 x 32-bit slots, BCK 3.072 MHz. So wuji-f 0x4000000 is
  **required**, not just preferred.
- The acf 0x06 value 0x24e8 matches the 48 k / 64 fs / 32-bit / CHSEL-left reading. CHSEL is left on both amps; 0x07 picks
  the slot.
- Sequence, per vendor `aw882xx_dev_init` + `aw_dev_reg_value_check` + `aw882xx_device_start`:
  1. Write the acf Music set in acf order. Force SYSCTRL |= PWDN | AMPPD | HMUTE | ULS_HMUTE, clear I2SCTRL3 bit 5 (TX), and
     set SYSINTM 0x03 = 0xffff (gen.py already does all of this).
     - This is Android's exact write set, so C6's "never above 0x3f" becomes "never anything outside the acf set".
     - Widen the WujiAudioAmp.c parse() window from 0x04-0x3f to 0x03-0x7f. Skipping 0x80-0x89 (zeros beyond REG_MAX 0x80)
       is a judgement call; Android writes them.
  2. Dither off (0x25 bit 15). LPC off (0x3A bit 8; already 0 in the acf).
  3. PWDN = 0, wait 2 ms. Require **CLKS | PLLS** (AW_IIS_CHECK; not PLLS alone) within 10 x 2 ms. On failure: PWDN = 1, log
     SYSST, abort this amp.
  4. AMPPD = 0, wait 1 ms. Require BSTS (bit 9) | CLKS | PLLS. NGCTRL3 0x52 bit 0 = 1 in the acf, so SWS is not required.
     Abort on UVLS 14, **BSTOCS 11** (missing from b6), OCDS 3 or OTHS 1: AMPPD = 1, PWDN = 1.
  5. Keep TX off for the first tone.
  6. ULS_HMUTE = 0 (bit 15). Restore dither.
  7. Set SYSCTRL2 VOL to the mute value 1023, then HMUTE = 0, then ramp VOL down to the target in steps of 64 (vendor fade).
  8. Read SYSINT 0x02 to clear it.
- Stop: ULS_HMUTE = 1, HMUTE = 1 with a fade-out, 5 ms, TX off, 1 ms, AMPPD = 1, PWDN = 1.
- **Contract bug in today's code.** The existing `power_up` ends with `aw_write(SYSCTRL, ctrl)`, where ctrl is the script's
  SYSCTRL.
  - A gen.py script holds the load-state 0xd343, so that write would power the amp straight back down and mute it.
  - power_up would still return "up" because PLLS was seen. Do not stage the gen.py files without rewriting power_up.
- **No script means no power-up (fail closed).** Do not fall back to a default power-up: bits 14 and 6, the boost block
  (0x40-0x63) and VOL (reset 0 = 0 dB, louder than the acf's 0x21) would all be unproven.
- **Staging.** Stage aw882xx_acf.bin, or the two derived texts, the official way: proprietary-files + firmware_tools into
  firmware/audio. Pin the sha256.

### K5. Smaller corrections
- **M1 confirmed.** adsp.mdt phdrs 29 and 53 are PT_LOAD with filesz 0 (bss of 23.9 MB and 2.4 MB), so their .bNN are
  correctly absent.
- **M4 (dump) becomes a check.** Read 0x00-0x7f once at reset (look mode), and do a read-back diff against the acf after the
  replay. The diff also proves the writes landed.
- **Option 3 still has no tone generator.**
  - The 0x2418 TESTIN 0x30 / TESTOUT 0x2D registers are the algorithm-auth mailbox.
  - DBGCTRL is at 0x25 on 0x2418; 0x14 was the 2113 address.
- **There is no on-chip DC protection.** `aw882xx_dev_dc_status` reads the ADSP algorithm. The hand graph has none, so DC
  safety rests on the sine table (zero-mean) and on muting before the graph stops; the code already does that order.
- **Pop at unmute.** speaker() plays 40 ms of *tone* before amp power-up, so the unmute lands mid-sine. Pre-roll silence
  instead (`play(40, false)`), unmute with the VOL fade, then play the tone.

### K6. Hardware risks, ranked
1. The SoC driving GPIO 123 (SD0 or QUAD01) against the amps' DATAO. Fixed by K3.
2. A wrong or partial amp configuration: reset-default boost, or VOL 0 dB. Fixed by K4 (acf replay, fail closed).
3. Full-scale noise from a framing error, with no Awinic protection module in the graph.
   - Use an **amp-side** cap plus a low stream level. The stream level alone cannot guard against mis-framing.
   - First tone: stream -24 dBFS (`kSine >> 4`; today's `>> 3` is -18 dBFS) and VOL = acf 0x21 + 0x80 (about -12 dB, if the
     vendor comment's ~0.094 dB/step holds), for 1 s.
   - Then -18 dBFS at the acf VOL for 3 s.
4. Battery at or above 30 % (`native_battery_stats[1]`), because BOP and boost run from VBAT. Never vote off L12B_E0 or L1G_E0.
5. The first PAS, the SMMU S2CR writes and the shared SCM lock (unchanged from b6 §5).

### Corrected plan
1. M1: scripts/stage-adsp-firmware.py, modelled on stage-wifi-firmware.py, plus addon-add-dir.py.
2. Stage the amp config the official way: aw882xx_acf.bin (Lenovo vendor blob) -> firmware/audio/aw882xx-34.txt and -37.txt
   (gen.py output). Pin the sha256 in proprietary-files.
3. WujiAudioAmp.c:
   - parse() window 0x03-0x7f;
   - power_up / power_down rewritten to K4;
   - no script means no power-up;
   - read-back diff after the replay;
   - one reset dump in look mode.
4. WujiAudio.cpp:
   - SD1 in openGraphs;
   - mux 122/124/125 only;
   - `play(40, false)` pre-roll;
   - tone at `>> 4` for 1 s, gated on battery >= 30 %;
   - amps down before graph stop (kept).
5. Free text by deleting rungs B-D and the SCL sampler.
6. One boot, wuji-f 0x4000404. Expected ladder: dump -> ADSP ready -> SPF -> SMMU -> PRM 3072000 -> graphs -> amp
   `CLKS|PLLS` -> `BSTS` -> unmute -> tone -> down.
7. If PLLS is set but there is no sound, suspect, in order: ULS_HMUTE or HMUTE read-back, the VOL value, then the 0x07 slot
   select. **Not the SD line.**
8. Later: pandora's ACDB-graph route on this ACDB, with GKV DeviceRX Speaker (the pandora GKV with DevicePP 0xac000100 is
   not in it), and the Awinic ADSP module for protection.
