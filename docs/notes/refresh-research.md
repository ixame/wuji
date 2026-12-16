# wuji (TB324ZC, SM8850) iPadOS 27: why UFO shows 60 Hz, and the path to 120 Hz

Read-only research, 2026-12-17. No adb (tablet not in Android: `adb devices` empty); evidence from
captures/, wuji-align, UniXNU/drivers/GopFramebuffer (pin 2bb3503), refs/ and the 24A446 dyld cache.

## TL;DR

* The panel is **already at 120 Hz** under our kernel. The boot loader leaves the RM693A0 in DT `timing@0`
  (120 Hz, its default), so the tear effect (TE) runs at about 120 Hz. The UEFI display driver sets INTF1 autorefresh to
  `0x80000002` (one transfer every **2** TEs = 60 fps of content). `WUJI_F_DPU_PANEL120` (0x200000, set in b11a's
  wuji-f 0x5e200af and 0x5a200af) rewrites it to `0x80000001`. apfs-133-b11a-B measured this:
  `intf1 62 -> 120 transfers/s`, TE 125 Hz. This happens about 102 s after boot.
* So the 60 Hz you saw comes from iPadOS, not the panel. There are two likely causes, and they stack:
  1. **Safari caps rAF at 60 fps by default.** WebKit's `PreferPageRenderingUpdatesNear60FPSEnabled` is in the 24A446
     cache (dyld_shared_cache_arm64e.07/.11). It defaults to on, so TestUFO in Safari reads 60 even on a real
     M-series iPad Pro. Switch it off in Settings > Apps > Safari > Advanced > Feature Flags
     ("Prefer Page Rendering Updates near 60fps"), or test with a native CADisplayLink app.
     Also check that Low Power Mode and Accessibility > Motion > Limit Frame Rate are off.
  2. **There is no evidence that iPadOS gets a 120 Hz `IOMFBDisplayRefresh`.** The board passes `vsync=120 vsync-fixed=1`
     (GopFramebuffer publishes IOMFBDisplayRefresh through the original setDisplayRefreshProperties in
     `registerService()` when `primary && hz>60`). But the only display property dump from a vsync=120 boot has
     **no IOMFBDisplayRefresh key**: just `IOMFB Debug Info`, `IOPowerManagement`, `IOMFBNumLayers`. That dump is the
     stale slot in captures/apfs-133-b11a-B/log.bin with `[cmdline] ... wuji-f=0x42200af`, from the apfs-125..131 era,
     all vsync=120. Without the key, CoreAnimation keeps its default 1/60 s heartbeat (pudding BRINGUP_STATUS.md:933 and
     data-a-live PLAN.md:489/496 found the same).
     No vsync=120 boot has the `prepare calls ... vsync hz= ... refresh=` row (log groups display/gpu are off since about apfs-94).
     Every older row reads `vsync hz=60 sent=0 arms=0 ... start=1 refresh=0`, so no client ever registers for vsync
     messages. The render server paces itself by its own timer at the published min interval.

## 1. What iPadOS sees and what the panel runs

### Published to iPadOS
| Item | Value | Source |
|---|---|---|
| boot args | `vsync=120 vsync-fixed=1` | wuji-align/board.toml:117, confirmed in boot.img and launchd boot-args |
| refresh tick | `IOTimerEventSource` at 1e9/hz ns (`native_legacy_refresh_hz()` = boot-arg vsync). Only arms when a vsync client registers, which never happened (`sent=0 arms=0`) | GopFramebuffer NativeLegacyDisplay.cpp startVsync/armVsync |
| IOMFBDisplayRefresh | Should be min = max = 2^32/120 (vsync-fixed) through slot 301 getRefreshAttributes + original setDisplayRefreshProperties (`_native_legacy_set_refresh_properties` 0xfffffe000a296ca8). **Not present** in the one vsync=120 property dump we have | log.bin [display] D000-D004 |
| Detailed timing / EDID | Synthesized CVT-RB at `vsync` Hz (60 when the arg is missing) | NativeLegacyDisplay.cpp:2127/2223 |
| 60 Hz constants | The generic slot 301 hard-codes min interval 0x04444444 (1/60 s). GopFramebuffer overrides it only when hz>60. Timing fallback is 60 | sheng build-gop-legacy-display.py:165-176 |
| Prefer-60fps in Safari | Default on | WebKit pref in dyld cache |

Open question: what happened in the vsync=120 boots? Either `primary` was false when `registerService()` ran, or the iPadOS 27
setDisplayRefreshProperties publishes somewhere else, or nothing got logged. The next boot should turn on the display log group
(`log_display_on` in BootLog.c:2838) so the `[display]` dump and the `refresh=` counter come from a 120 boot.

### What the panel actually runs (captures/wuji-gpu/wuji.dts:39267, Android logcat in apfs-133-b11a-A)
* Panel: Tianma RM693A0, 1600x2560, DSI **command mode** with TE pin, DSC 1.1 (8 bpp, 10 bpc, 2 slices of 800x256), one
  link at `0x58be0480` = 1.489 Gb/s per lane, the same in every mode.
* Timings (switch = `FE 00; 38; FE 00; 2F xx`):
  * timing@0 = 120 Hz (2F 07, **default**, what UEFI/ABL programs), v-fp 0x28.
  * timing@1 = 165 Hz (2F 00, with extra FE 40 regs 16/18/1a/1c/1e in its on-command), v-fp 0x38.
  * timing@2 = 144 Hz (2F 05).
  * timing@3 = 60 Hz.
* Android's DisplayManager lists 165/144/120/60/30. defaultMode 2 is 165 Hz, and renderFrameRate is 165 under Android.
* Under our kernel:
  * The TE measured at 118-125 Hz (WujiDpu.c dpu_measure_te; tear sync `0018003c` = vsync count 60 =
    19.2 MHz / (120 * ~2626 lines)).
  * Autorefresh left by UEFI is `80000002`, which gives 59-62 transfers/s.
  * After PANEL120 it is 120 transfers/s (apfs-133 B, 102.2 s).
* So the scanout is now 120 fps of whatever is in the panel memory (0xfc800000). Content gets there through the GPU copy
  (fb-gpu=1), with no TE sync, so it tears.

## 2. Ways to get higher refresh

**(a) Raise the published or emulated rate only.** This is the right lever now, because the panel already scans at 120
(after PANEL120). Raising it would be pointless only if PANEL120 were off: then 60 transfers/s, and anything above 60
duplicates or drops frames.
* Effort: hours, 1-2 boots.
* Risk: low.
* What to do:
  1. Prove the key is there. Turn on the display/gpu log groups for one boot, read `[display]` and `refresh=` (event 5 counts
     getRefreshAttributes at >60 Hz), and add a one-line IOLog in LegacyDisplayProbe of
     `getProperty("IOMFBDisplayRefresh")` after registration.
  2. If it is missing, publish it ourselves the way pandora 0220 does: `setProperty("IOMFBDisplayRefresh",
     {displayMinRefreshInterval=2^32/120, displayRefreshStepMachTime=0})` on the NativeLegacyDisplay object before
     registerService. Pudding's verified six-key form: min/max interval 0x2222222, MachTime 0x270ff, step 0.
     Keep step 0: no APT claim. APT would put animations without a range at 60-80 Hz, as pandora found.
  3. Gate it on `wuji_dpu_te_hz()` or the PANEL120 result, so 120 is published only when the panel really transfers at 120.
     The DPU survey runs about 4 s after the battery starts, which is after registerService. So either publish
     optimistically and fall back to 60 when PANEL120 fails, or move the autorefresh write earlier. porting.toml's next_action
     already plans to "derive native_legacy_refresh_hz from the survey".

**(b) Ask the boot loader / UEFI for a faster mode.** Not needed for 120: the boot loader already leaves the 120 Hz timing,
and only its autorefresh=2 halves it. We fix that at runtime. 144/165 would need a modified ABL/XBL display configuration
or a different default timing in the panel DT that UEFI reads (dtbo). Those images are signed or flashing-only.
* Effort: large.
* Risk: brick-class.
* Not recommended.

**(c) Reprogram DSI/DPU ourselves for 144/165.** In command mode the link clock does not change between modes: 165 Hz needs
about 5.4 Gb/s of DSC payload against 5.96 Gb/s on 4 lanes. So the steps are:
  1. Send the DCS switch (`FE 00; 38; FE 00; 2F 05|00`, plus the FE 40 block for 165) through the DSI0 command FIFO that
     WujiBacklight and WujiDisplayStandby already use.
  2. Retune the INTF1 tear-check vsync count (0x288 bits 18:0 = 19.2e6 / (fps * vtotal): about 50 for 144, about 44 for 165)
     and the sync heights. Follow mainline dpu_encoder_phys_cmd tearcheck_config.
  3. Keep autorefresh at 1, then measure the TE again.

* No PHY/PLL work is needed.
* Effort: 1-2 days, 3-5 boots.
* Risk: medium. A DCS write while autorefresh runs could blank or corrupt the panel, a wrong vsync count tears. Recovery is a
  reboot.
* Value is low:
  * iPadOS ProMotion tops out at 120, and Apple ships no 144/165 panel, so CA likely clamps.
  * The 500 MHz GPU cannot sustain 120 at 1600x2560 in heavy scenes anyway.
* Defer.

**What the official ports do:**
* pudding (Xiaomi 17, same SoC, iPadOS 17): raised `sheng-vsync=60` to `120` with `vsync-fixed=1`, and verified on hardware
  that a 120 Hz fixed IOMFBDisplayRefresh was published. Frame rate itself was not measured; they were stuck on other
  bottlenecks.
* pandora / data-a-live (SM8850, iOS 16, command mode): autorefresh 80000001 (12 frames per 100 ms = 120 Hz), plus its own
  IOMFBDisplayRefresh. Measured **102-113 fps** in animations, GPU-bound and thermally capped at 500-726 MHz.
* sheng (iPadOS 27 and macOS): `vsync=120 vsync-fixed=1`. Up to about 115 fps reported in macOS Minecraft.
* None of them switch the panel's own mode beyond what the boot loader left.

## 3. The iPadOS side
* CoreAnimation reads `IOMFBDisplayRefresh` from the framebuffer service: `displayMinRefreshInterval` (32.32 seconds) and
  `displayRefreshStepMachTime`. Both strings are in the 24A446 cache (.01/.05).
* The shortest interval becomes the period of CA's frame timer when no step is published. That also drives
  `CADisplay.maximumFramesPerSecond` / `UIScreen.maximumFramesPerSecond`.
* `CADisableMinimumFrameDurationOnPhone` is phone-only, so iPads do not need it.
* `CA_FRAME_RATE_POLICY` is present (pandora: =2 lifts the 60-80 APT cap).
* `CADeviceSupportsAPT` is a MobileGestalt-backed capability. The identity is iPad17,x (iPad Pro, ProMotion), so APT may be
  claimed and push range-less animations to 60-80 Hz. Check for it if animations stay at 80. No `DeviceSupportsProMotion` or
  `DeviceSupports120Hz` strings are in the cache. The relevant knobs are IOMFBDisplayRefresh plus APT.
* Safari: `PreferPageRenderingUpdatesNear60FPSEnabled` (see the TL;DR).
* Can the GPU sustain 120 (Adreno 840 fixed at 500 MHz, pandora_gpu_perf=9; anything ≥578 MHz resets the board)?
  * Frame copy: each frame is a GPU copy of 16 MB into panel memory (about 2-3 ms, W-rows `done=2-3ms`). At 120 Hz that is
    about 3.9 GB/s, which fits.
  * Cache maintenance: CPU-side flushing per submit costs 2-4 ms (no hardware coherence).
  * Pandora comparison: on the same SoC, 2.7 MP at 500-726 MHz reached 102-113 fps, GPU-bound. Wuji has 4.1 MP (1.5x),
    a fixed 500 MHz and the copy.
  * Estimate: simple content (TestUFO, scrolling, plain animations) about 100-120 fps. Blur-heavy SpringBoard, Control Center
    and app-switcher transitions about 60-90 fps.
  * Biggest win: zero-copy DPU scanout (WUJI_F_DPU_SCANOUT), which flips at TE. It removes the copy and the tearing.

## Recommended plan
1. **Free test first:** switch off the Safari "Prefer Page Rendering Updates near 60fps" flag, check Low Power Mode and Limit
   Frame Rate, and wait more than 105 s after boot (PANEL120 lands at about 102 s). Then rerun TestUFO.
2. **One diagnostic boot** (b11a args plus the display/gpu log groups): confirm whether `IOMFBDisplayRefresh` is in `[display]`,
   check `refresh=`, and check `wuji dpu: 120 Hz ... -> 120 transfers/s`.
3. **If the key is missing:** publish IOMFBDisplayRefresh in LegacyDisplayProbe (pandora 0220 form, step 0, gated on PANEL120).
   About half a day.
4. **Later:** zero-copy scanout at TE for smooth, tear-free 120. Treat 144/165 via DCS as an optional experiment only after
   that, if ever.
