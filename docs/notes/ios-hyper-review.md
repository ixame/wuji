# ios-hyper (melvincarroz/ios-hyper, main @ 37ab547, 2026-12-16): review for wuji

Clone: <scratchpad>/ios-hyper (blob-less history fetched; nothing built or run).

## 1. What it is

- **Target:** Xiaomi 17 Pro Max ("popsicle"), SM8850 / Adreno 840v2 (chip id 0x44050a01), under Gunyah. It is the same
  SoC as UniXNU-pudding (Xiaomi 17). It dual-boots with HyperOS: fastboot boot of a Mu-Silicium UEFI, then a resident UEFI
  loader app (`arch/arm64/boot/`), and the iOS system goes in an Android DSU image.
- **iOS:** iOS 27.0 (24A437 iPhone12,1 IPSW in the README; Metal docs also mention 27.2 24B119). The phone presents itself as
  iPhone19,3.
- **Kernel approach:** it is a fork of **HakiOS** (oosexgang/hakios-xnu-kernel). It builds Apple's open-source XNU
  (xnu-12377.121.6) from source, adds an overlay (`kernel/overlay`, `drivers/board` -> `bsd/dev/board`, `drivers/iokit` ->
  `iokit/Kernel`) and 7 topic patches (`kernel/patches/0001-0007`). Apple's closed kexts are replaced by small stand-ins:
  MiniIOMobileFramebuffer, MiniIOSurface, MiniAppleKeyStore, its own AMFI/sandbox policy and minicrypto. The root and /var
  live in RAM. There is no hypervisor of its own and no emulation, apart from trapping a few arm64e instructions
  (`arch/arm64/kernel/a64emu.c`). Darwin user space is unmodified apart from PAC, but it has **dylibs injected** into
  SpringBoard, backboardd and other processes (`components/*`, `darwin/userland`). This is a different architecture from
  UniXNU/wuji, which uses Apple's prelinked kernelcache, real kexts and the legacy display.
- **GPU stack:** kernel Adreno gen8 driver (`drivers/board/adreno_gen8.c`, from dada's Adreno 830 driver, APSL). User space
  reaches it through an emulated msm-DRM interface (`drivers/iokit/BoardGPU.cpp`). Metal runs on their own Metal plug-in or
  UniXNU AdrenoMetal -> metal2vulkan -> Mesa **Turnip**. GL ES runs through zink.
- **Maturity:** about 154k lines of C/C++ in the kernel and drivers and about 200k in components. The code is real and
  dense, with dated, log-backed comments for each experiment (Oct to Dec 2026). The README claims a lot: 120 Hz direct
  scanout, DCVS GPU to 1050 MHz, cameras with a GPU ISP, Face ID, VoLTE/SMS/5G, sensors through the ADSP, haptics, GPS, App
  Store, iCloud through a USB bridge to a Mac. For every claim checked, matching code exists. I could not verify any of it on
  hardware. Gaps the README admits: no USB to a PC while iOS runs, battery % estimated from voltage, no AirDrop, no Siri.
  There is no system sleep/suspend (only PSCI retention idle). Some features involve DRM circumvention (unfairplay app
  decryption, ipatool), which we should not touch.
- **Activity:** the public history starts 2026-12-13: 80 commits in 4 days (75 by melvincarroz, 5 by "ios-hyper tester").
  Branches: main and uefi-diag. The private history (Desktop/XiaomiOS/work) is referenced but not published.
- **License (precise):** there is no single LICENSE file. `LICENSES/other/APSL-2.0` and `LICENSES/preferred/MIT` exist, and
  NOTICE.md assigns them:
  - **APSL-2.0** covers the kernel overlay and patches, which includes **all of `drivers/board/*.c` and `drivers/iokit/*.cpp`**
    (kernel/lib.sh maps them into the XNU tree; most have no SPDX header). It also covers `crypto/`, `fs/`, `security/`,
    `arch/arm64/kernel`, `arch/arm64/boot` (the loader) and `userland/`.
  - **MIT** covers `tools/`, `workbench/`, `arch/arm64/boot/dts/`, `build.config.*`, the docs and `components/metal/plugin`.
  - **GPL-2.0-only** covers `drivers/board/Peach*` (UniXNU's Peach core).
  - Several items are marked by the author as "ideas only" from other ports.

  **Consequence for wuji (BSD-2-Clause-Patent):** we may copy APSL code only as separate files that keep the APSL-2.0 notice.
  Those files then stay APSL Covered Code, which is file-level copyleft: modifications must be published if deployed. That is
  compatible with an XNU-based kernel, but it changes the license of those files. **Recommendation: take ideas, register
  facts and sequences, and write our own code.** Where they cite permissive upstreams, go to those directly: Linux msm/dpu
  (register facts), Qualcomm sensinghub (BSD-3-Clause-Clear), ios-redfin sns (MIT). The MIT tools/workbench can be copied
  with attribution.

## 2. Feature comparison (ios-hyper vs wuji)

| Area | ios-hyper | wuji | Verdict |
|---|---|---|---|
| GPU clocks/DCVS | GMU HFI perf table (15 GX entries incl. off, **2 GMU levels** 475/700) + bus table; governor 222..1050 MHz, 16 ms look, wake at 902, frame-time rule (4 ms), thermal cap; **no ACD, no LM**; runs to 1050 MHz ("turbo") on the phone. `adreno_gen8.c:1166-1300, 1425-1520, 3930-4219` | Fixed 500 MHz; DCVS >= 578 MHz reset (apfs-71..78); ACD + LM/CLX added since; perf table has **19 GX entries (18 + off)** and **5 GMU entries (4 + off)** (`WujiGpu.c:1238-1250, 1536-1600`) | **They are ahead.** Their evidence: 578-1050 MHz is stable on SM8850 without ACD. See item A |
| Display scanout | **Direct scanout working:** apps-SMMU bank of stream 0x800 (stage-1 bank left by UEFI with translation off) given own tables: low 4 GB 1:1 + 6 slots of 8 MB at IOVA 0x10000000; VIG0/VIG1 SRC0_ADDR -> IOSurface pages; QSEED3 bilinear scale; CTL0 flush bit 0/1/17 + wait, CTL_START if not latched; restore on exit. `backlight.c:563-1110`, `MiniIOMobileFramebuffer.cpp:2600-2660` | WujiDpu.c scanout bank (wuji-f 0x80000) written, **never run**; GOP copy + INTF1 autorefresh 120 | **They are ahead (proven on the same DPU v13).** Item B |
| Refresh published to iOS | 120 Hz: TimingElements (VerticalAttributes SyncRate hz<<16, ElementData), `IOMFBDisplayRefresh` {displayMin/MaxRefreshInterval = 2^32/hz, ...MachTime}, `IOMFBNumLayers` {MaxNumLayers 1}; panel 120 Hz DCS sent by DSI command DMA. `MiniIOMobileFramebuffer.cpp:664-812`, `backlight.c:369-530` | Not published | Ideas for item C |
| DSI/DCS | Command DMA path for DCS (FIFO path was ACKed but ignored by the panel). `backlight.c:369-495` | WujiBacklight | Note: if our DCS FIFO writes are silently ignored, command DMA is the fix |
| Sensors | **In-kernel sscrpcd**: FastRPC to the ADSP sensors PD (GLINK "fastrpcglink-apps-dsp", ctx PD 2, IOVA \| 5<<56 for compute-cb@3, client id 1..255) + apps_std file service serving a pack of the vendor sensor JSON/registry from RAM; then SEE QMI 400 protobuf -> HID orientation/accel/gyro/ALS/proximity via injected backboardd lib. `fastrpc_sm8850.h`, `ssc_sm8850.h`, `sm8850_dsp.c` (servreg 0x42 check ~3054), `imu.c:1019+` | WujiSensors.c QMI-400 client written; porting.toml says the sensors static PD "has no owner in wuji or in the references" | **This is exactly our missing piece.** Item D |
| Haptics | CS40L26 ROM effects via mailbox 0x13020 (`haptic_cs40l26.c`), AW86927 (`haptic.c`); Darwin "Actuator" through audio plug-in | none | Depends on the TB324ZC part (its DT lists a haptics chip on APPS I2C). Idea only |
| Audio | ADSP + CS35L43 amps + **microphones** (WCD/LPASS through the DSP, `mic.c`, `sm8850_adsp_mic_{cal,seq}.h`) + speaker guard | Speakers through SPF work; mic reserved bit | Mic sequencing on SM8850 SPF is a reference for our mic work |
| Video decode | Software H.264/HEVC: FFmpeg registered with `VTRegisterVideoDecoder` in an injected dylib (`components/video/src/videodec.c`) | none | Idea (item F); needs an injection or loading mechanism on our side |
| Camera | 4 sensors, CSIPHY/CSID-lite/IFE-lite to memory + GPU ISP (`camera_sm8850.c`, `components/camera/src/gpu_isp.c`) | none | Different sensors; the IFE-lite/CSID/SMMU sequencing and Gunyah SMR rules apply |
| Modem | MPSS via PAS, IPA 5.5 data path, QMI NAS, VoLTE, SMS (`mpss.c` 11.5k lines, `ipa.c`, `nas.c`, `cell.c`) | none (Wi-Fi SKU; 5G SKU unknown) | Only relevant for a 5G SKU |
| CPU idle | PSCI CPU_SUSPEND retention (power_state 0x4) when the next timer is far; WFI otherwise (`psci_smp.c:130-200`, patch 0002) | 0074 P6 retention (cpus 1-5, opt-in) | About the same; theirs runs on all CPUs and is gated by timer distance |
| Sleep/suspend | none | none | No help |
| USB | Loader-only (UEFI); none while iOS runs | XDCI/CDC console, Apple USB stack bit | **We are ahead** |
| Battery | % estimated from voltage; time-to-empty/full math (`battery_core.h`) | battmgr | We are ahead; their TimeRemaining/AvgTimeToEmpty math is a small idea |
| Wi-Fi/BT | ath12k + UniXNU Peach; BT QCA UART, HID keyboards (`hid.c`, `MiniIOHIDResource.cpp`) | same families | About the same; BT HID keyboard is an idea |
| Gunyah/SMMU | Documented rules: global SMMU regs are **emulated**, so use plain `ldr/str` only (never `str wzr`); SMR writes must match DT `iommus` stream/mask (a masked SMR caused a data abort, mask 0x2 read back 0); no bypass, unmatched streams fault; context-bank regs are real hardware; **reading qfprom (0x221c8000) stopped the SoC ~28 s later**; DC ZVA/bzero faults on some stage-2 mappings (`mmio.h:1-40`, `mpss.c:2310-2330`, `camera_sm8850.c:1230-1240`, `adreno_gen8.c:1221`, patch 0002:2137) | ArmSmmu4K kit; own banks | Check ArmSmmu4K against these rules (item E) |

## 3. Worth borrowing (prioritized)

**A. GPU above 500 MHz (high benefit, low to moderate risk, ideas and facts only).**
- Their table is shaped to KGSL's limits: at most 16 GX entries including "off" (they drop 191, 282 and 461 MHz to fit
  15), and only **2 GMU (CX) levels**, 475 MHz at 0x38 and 700 MHz at 0x80. The comment says the GMU firmware is KGSL's and
  `gx_votes[16]` is the limit. Ours sends 19 GX and 5 GMU entries. Hypothesis to test first, which is cheap: send a
  15-entry GX table plus 2 GMU levels, then try fixed 578 and 646 MHz.
- Their HFI GX_BW_PERF_VOTE is `{hdr, ack_type=1, freq_idx, bw_idx}`. They found that an older layout silently pinned the
  core at 160 MHz. Ours already uses this layout.
- The bus index goes with every level, from the DT bus-freq.
- They need no ACD/LM on the same SoC. With A/B images we can check whether ACD helps or hurts.
- Governor details worth copying as ideas: 16 ms look; wake at about 900 MHz after idle (this fixed Liquid Glass lag); a
  frame-time rule ("speed at which the longest submission would take 4 ms"); rest at 222 MHz after 300 ms idle; floor
  422 MHz while drawing; stuck-core ceiling guard.
- Where it goes: `package/WujiGpu.c` (perf table, `gpu_opps`/`gmu_opps`) and the DCVS thread in `WujiGpu.c:4525+`. Keep it
  behind a wuji-f bit.

**B. DPU direct scanout (high benefit: removes the per-frame CPU copy and the tearing; moderate risk).** Their sequence
runs on the same DPU v13 and SMMU, and our WujiDpu.c has never run. Specific findings to check against WujiDpu.c:
- UEFI leaves stream 0x800 on a stage-1 bank with SCTLR.M=0. They reuse that bank rather than allocating one: no SMR/S2CR
  writes, which avoids Gunyah's SMR filtering. Its context registers accept TTBR0/TCR/TCR2/MAIR0.
- Keep the low 4 GB identity-mapped so the GOP buffer keeps working, and map frames at IOVA 0x10000000 slots.
- SCTLR = M|TRE|AFE|CFIE|CFRE (fault and terminate, never stall: a stalled fetch hangs the pipe). Wait 40 ms, check FSR,
  and roll back on any fault.
- Write SRC0_ADDR/ystride/size per VIG half. Flush CTL0 with bits 0, 1 and 17, poll FLUSH==0, and write CTL_START once if
  autorefresh does not latch.
- Seam fix when the two halves scale: the left pipe fetches 2 extra columns; the right pipe starts 2 columns earlier with
  +1/4-column phase and preload +2 ("variant 7"). Variants 2 and 3 (right-pipe pixel extension) **hung the display
  permanently**.
- Where it goes: `package/WujiDpu.c` + `WujiDpuPresent.cpp`. Risk: a display hang. Mitigation: the same rollback and the
  Gunyah watchdog.

**C. Publishing 120 Hz to iPadOS (medium benefit, low risk).** The keys `IOMFBDisplayRefresh` (min/max interval
2^32/hz and MachTime) and TimingElements with `VerticalAttributes.SyncRate = hz<<16`, plus `IOMFBNumLayers {MaxNumLayers:1}`
(forces GPU compositing into one frame, which direct scanout needs). With the real IOMobileFramebuffer/legacy display in
wuji, check which of these the 24A446 legacy path reads before adding them in `LegacyDisplayProbe.cpp`/the display patch.
Also note their DCS lesson: use command DMA when FIFO DCS is ignored (for our FE 00/2F 120/144/165 Hz timing switch).

**D. Sensors through the ADSP (high benefit: rotation, ALS auto-brightness; moderate effort).** The missing step in
porting.toml is "sensors static domain owner". ios-hyper's answer is that SEE (QMI 400) does come up once the ADSP runs,
but it lists no physical sensors until someone acts as sscrpcd. That means: a FastRPC attach to PD 2 over GLINK
"fastrpcglink-apps-dsp"; DSP addresses = IOVA | (session 5) << 56 (qcom,dsp-iova-format = 1; << 32 gave AEE_EBADSID); the
client id must be 1..255; register as adsp_listener; then answer apps_std fopen/fread/opendir/stat from a RAM pack of the
vendor's `json.lst` + sensor JSONs and keep the registry writes in memory.
- Where it goes: a new `package/WujiFastRpc.c` beside WujiAudioPas/QcomGlink, and WujiSensors.c as is.
- Use their protocol notes as documentation, and write from Linux fastrpc.c, the Qualcomm sensinghub headers and ios-redfin
  sns (MIT). Do not copy `fastrpc_sm8850.h` (APSL).
- Also needed: the SMMU stream for compute-cb@3 (our DT: SID 0x1005). They shared the touch bank because Gunyah grants
  only DT-matching SMRs.

**E. Gunyah hygiene checklist (low effort, prevents hangs).** Audit ArmSmmu4K and the other MMIO helpers:
- Plain `ldr`/`str` from a GPR on emulated SMMU globals, never `str wzr`.
- SMR stream/mask exactly as the DT `iommus` entries.
- Never read qfprom (pin the speed bin).
- No `bzero`/DC ZVA on device or stage-2 special mappings.

**F. Software video decode (medium benefit, user-visible: Photos/Safari video).** An FFmpeg H.264/HEVC decoder registered
with `VTRegisterVideoDecoder` in the playing process. It needs a way to load a dylib into media processes. The UniXNU
addon/trust path could carry a signed dylib, but injection is outside the official way, so evaluate before doing it. FFmpeg
is LGPL.

**G. Smaller ideas.** Haptics via the chip's ROM effects (no Android firmware needed) once we identify the TB324ZC haptic
part. Battery TimeRemaining/AvgTimeToEmpty/AvgTimeToFull from an averaged current. Their host-test workbench (MIT) for
register models. Retention idle gated on the next-timer distance (>= 560 us min residency, from DT c4 params) as a
refinement of 0074.

**Not worth taking:** the Mini* kext stand-ins, the RAM rootfs, the Turnip/metal2vulkan stack (our native path differs),
the dylib-injection UI hacks, and App Store/FairPlay/unfairplay (DRM circumvention). The modem stack matters only if a 5G
TB324ZC SKU is targeted.
