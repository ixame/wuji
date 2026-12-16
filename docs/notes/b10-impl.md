# b10 implementation: system sounds on the speakers, BT stats, P7 / P8 / P11

Worktree ~/code/unixnu/wuji-align (align/official at 768665c), uncommitted. No boot, no flash, no adb writes.
Addon unchanged: <scratchpad>/addon13 (plug-in and staging untouched).
Boot argument: **wuji-f=0x52200af** (command line still 991/1000). Dry fallback: 0x42200af.

## What changed and why

| # | File | Change | Source of the change |
|---|------|--------|----------------------|
| 1 | patches/xnu-12377/0073-unixnu-realtime-computation-clamp.patch (+ series) | thread_policy_set holds a THREAD_TIME_CONSTRAINT computation past max_rt_quantum to max_rt_quantum (when constraint >= max) instead of refusing it | UniXNU 46e7331 macOS-DroidVM 0041 hunk, verbatim. apfs-131: audiomxd's IO thread for ShengAudioDevice refused (1200000 > 960000 ticks at 19.2 MHz) -> "IO Stopped after 0 frames" |
| 2 | package/ButtonProbe.cpp | every power report (physical and sheng_buttons_press) held >= 300 ms | iOS IOHIDKeyboardFilter processLockKeyDelay drops Consumer Power released inside 150 ms; sheng's macOS analogue is its 420 ms hold (PR 154). apfs-131: 149 ms press never reached backboardd |
| 3 | package/WujiAudio.cpp/.h | WUJI_F_AUDIO_SPEAKERS 0x1000000: service with the speakers, no boot tone; scripts loaded once before pathUp (tone's order, loadForService); lock press 300 ms; serve[0]/serving text follow speakersAsked() | b6 safety design + b8 serve code (unchanged ladder: battery>=30 %, -6 dB clamp, status every 50 ms, DOWN before GRAPH_STOP, 5 s keep, quiesce via 0069) |
| 4 | package/WujiBt.cpp | strong native_bluetooth_ibs[8] / native_bluetooth_discovery[18] filled each 1 s stats tick | sheng BluetoothProbe.cpp:492-503 port; rows read 0 in apfs-131 only because nobody filled them |
| 5 | package/WujiWifiProbe.cpp, WujiWifi.h | P7 idle back-off: msiWait up to 10 ms (20 ms after 30 s quiet) when not busy for 2 s, station OFF/IDLE, no teardown, scan count unchanged; any busy step / MSI / sheng_wifi_wake returns to 1 ms. Off switch wuji-f 0x40000000 | wuji perf P7 |
| 6 | package/WujiGpu.c | P8: fixed level votes the DT bus-min index (500 MHz -> 2, 5285156 KBps; was 1, 2136718); GX vote unchanged; pandora_gpu_bw still overrides; off switch wuji-f 0x80000000. P11: read-only GMU XO busy counter thread with a [PUGPU] BUSY row every 30 s, DCVS never started | DT qcom,gpu-pwrlevels-1 (bin 0xfc); counter setup = the 3 writes of the DCVS thread |
| 7 | board.toml | wuji-f 0x42200af -> 0x52200af (adds 0x1000000; tone 0x400 stays off) | |
| 8 | porting.toml | findings for audio/gpu/network/bluetooth, feature-gate list (0x1000000, 0x40000000, 0x80000000), audio paths add 0073 + ButtonProbe.cpp | |

Bits: 0x1000000, 0x40000000, 0x80000000 were not read anywhere in wuji-align (only in the wuji-wifi worktree's out-of-tree GPU/sleep experiments).
Settings Wi-Fi / Bluetooth need no code change per b10-verify (BT reached PoweredOn and scanned on apfs-131; Wi-Fi scans through wifid/supplicant); this boot checks them by hand.

## Build checks done (host only)

- cc1.py / build recipes, -Werror, old vs new: WujiAudio, WujiBt, WujiWifiProbe, WujiGpu, ButtonProbe (wuji-hid-input recipe, outputs redirected), thread_policy.c (osfmk/DEVELOPMENT recipe): all rc 0; warnings identical old/new.
- Literal-format checks (printf/IOLog format attribute) for the new WujiWifiProbe, WujiGpu and WujiAudio log lines: clean.
- Section growth (non-DWARF), no __TEXT string/const growth anywhere:
  - WujiAudio __text +256, __DATA_CONST +16
  - WujiBt __text +192, __DATA __common +136
  - WujiWifiProbe __text +528, __DATA_CONST +174
  - WujiGpu __text +952, __DATA_CONST +229, __bss +8 (TEXT __cstring/__const unchanged)
  - ButtonProbe __text +60
  - thread_policy.o __text +24
  Total __text +2012 B; check the linked kernel's __TEXT_EXEC / __DATA_CONST budget at build time (fix-wuji-prelink.py report).
- git apply: fresh shared clone of feeds/xnu-3199e8bc at ac9718f, the last build's xnu-patches.list (148) + 0073 = 149/149 applied; resulting thread_policy.c identical to the compiled copy; 0073 reverse-checks.
- board.toml / porting.toml parse (python3.12 tomllib); kernel_args length 991.

## Expected log lines (pass criteria)

Kernel / audio server
1. No `thread_policy_set failed` / `configure_thread_for_realtime` failure for audiomxd in the unified log. [audio-thread] row shows policy/tc non-zero and comp=960000 (clamped), not all zeros.
2. `audio: amplifiers loaded 0x3 (scripts 0x3)` after `audio: SPF ready`, before `audio: service serving (1, speakers) ...`; [audio-serve] dry=0.
3. First system sound (ConnectedToPower chime if charging, else the lock sound): `audio: serve start 1 (speakers): battery NN%, amplifiers on 0x3, ladder ~70-100 ms ... : playing` then ~5 s after StopOutput `audio: serve stopped (...)` with lost 0; unified log `IO Stopped ... after N frames` with N > 0. [audio-io] frames>0 writes>0; [audio-serve] faults=0, maxgap<=60, lost=0.
   - Note: the 87 s chime precedes serving (~130 s); it is expected to miss. The 260 s lock press is the deterministic test.
4. 260 s: `audio: lock-sound press: 1`; `wuji buttons:` reports +2; backboardd logs a Consumer 0xC/0x30 event; screen locks; a serve start follows within ~1 s. [audio-service] requests > 4, written > 0.
5. Audible: lock click on both speakers at reduced level (-6 dB clamp). No pop at amplifier ON/DOWN.

Bluetooth
6. [bluetooth ibs] / [bluetooth scan] rows non-zero (ext-param/ext-enable sent=reply, reports>0 while scanning).
7. Settings > Bluetooth: toggle off/on works; `[bluetooth proc] BlueTool=<pid>/2`; nearby devices listed.

Wi-Fi (P7)
8. `wifi: idle back-off 10/20 ms while polling with the station off or idle` at start.
9. 30 s rows: `wifi: worker cpu-ms X step-ms Y frames F interrupts I back-off B ms in W waits`; idle rounds drop from ~25000 to ~1500-3000 per 30 s and cpu-ms from 1300-2200 to < 300.
10. Settings > Wi-Fi scan list appears within the usual time; join by hand works; during association rows show back-off ~0.

GPU (P8 / P11)
11. `[PUGPU]: HFI GX vote 500 MHz, 5285156 KBps ACKED` (was 2136718).
12. `[PUGPU] BUSY: counting at the fixed 500 MHz, 5285156 KBps (no DCVS), a row every 30 s`, then `[PUGPU] BUSY: N s: busy X.Y% ...` rows every 30 s; no DCVS lines; no GPU reset/hang.

## Fail criteria and fallbacks

| Symptom | Action next boot |
|---------|------------------|
| any amplifier fault, `serve start ... dry`, maxgap > 100, reset during playback | wuji-f 0x42200af (dry) |
| still `thread_policy_set failed` | 0073 not in the image (check xnu-patches.list) |
| no 0xC/0x30 in backboardd at 260 s | press path: check `wuji buttons` report count and the 300 ms hold |
| Wi-Fi scan/join slower or lost frames | add wuji-f 0x40000000 (1 ms loop) -> 0x452200af (corrected b11; 0xd2200af was wrong: it set 0x8000000) |
| GPU reset/hang or ACK failure on the vote | add wuji-f 0x80000000 (index 1) -> 0x852200af (corrected b11; 0x152200af was wrong: it set 0x10000000) |

## Risks

- First real speaker playback through the service on wuji (only the boot tone played before); every start is the AW88480 ladder with the b6 rules.
- Physical power presses shorter than 300 ms are now extended to 300 ms (same as iOS behaviour on real hardware with the keyboard filter).
- The late-load path (battery < 30 % at SPF ready, loaded at the first start) is untested.
- P6 (core retention) is intentionally not in this boot.

## Independent review (b10) - fix applied in place

- WujiAudio.cpp abortOutput: on a latched amplifier fault (WhyAmp status/read failure, or WhyLadder: an amplifier that did not come
  on or unmute) with the speakers live, wuji_audio_quiesce() now drives both reset pins low right after the I2C DOWN and before
  GRAPH_STOP; log `audio: amplifiers held in reset`. Reason: power_down() returns no result, and a fault caused by a failing I2C bus
  means the DOWN may not have landed; b10 runs the ladder at every system sound instead of once a boot. The boot is dry afterwards
  either way (ampFault, quiesced). Compiled with the cc1 recipe: rc 0, warnings identical; __text +144, __DATA_CONST +33, no __TEXT
  string/const growth. porting.toml audio finding updated (toml parses).
- Fail criteria addition: `audio: amplifiers held in reset` in the log = an amplifier fault happened; next boot dry (0x42200af).
- Checked, no change needed: 0073 is byte-identical to UniXNU 46e7331's thread_policy.c hunk and applies to ac9718f (only patch
  touching that file); gpu_opp_bw_min matches the DT qcom,gpu-pwrlevels-1 bus-min column (bin 0xfc) and index 3 at 500/578 MHz was
  already voted and ACKED on wuji by DCVS (apfs-81, 0 failed), so index 2 is inside the proven range; the busy-counter writes are the
  DCVS thread's (also run on apfs-81) and the GMU never slumbers here; P7 backs off only in OFF/IDLE with netDone, every busy step
  restores 1 ms for 2 s, control requests and queued frames wake msiWait, auth/assoc/keys/up never back off, and the stack's own
  timers bound the wait (nw_wifi_wait_ms with polling briefly off). Known trade-off: a second power press inside the 300 ms hold
  merges into the first (double-click shortcuts on the power key).
