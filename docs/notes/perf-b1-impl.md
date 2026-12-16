# wuji perf batch B1 (P1-P5): what changed, expected log lines, how to read them

Worktree ~/code/unixnu/wuji-align. Not committed, not built, not booted. Plan: perf-plan.md (same scratchpad).

## Files

| File | Item | Change |
|---|---|---|
| patches/xnu-12377/0056-wuji-gpu-thermal-weak.patch | P1, P4, P5 | regenerated: still the weak GPU-cap symbols, plus the governor changes in bsd/dev/wuji_cpu.c. 0056 is the last patch that touches wuji_cpu.c, so no later patch needed regenerating. Filename and series unchanged. |
| package/WujiBattery.cpp | P2 | refresh 60 s -> 30 s (slow fields every 20th = still 10 min), a `wuji power:` row per refresh from cycle 4 on |
| package/WujiGpu.c | P3 | SUBMIT split (lock wait / lookup / ring wait / flush), KiB flushed, flush-walk BOs / entries / page looks |
| package/WujiAdrenoUserClient.cpp | P3 | WaitFence counters per client, split by timeout 0 / <= 2 ms / longer; one line per client at most every 30 s |

Patch check: the series applies with `git apply` (exact context; the build uses git apply) on a fresh `git clone --shared` of
UniXNU/out/feeds/xnu-3199e8bc at ac9718fb, using the last build's xnu-patches.list (146 entries) plus the new 0071. All 147 applied.
The resulting wuji_cpu.c matches the edited file byte for byte. Both clones were removed. A copy of the edited file is at
scratchpad/b1/wuji_cpu.c.b1, and the old 0056 is at scratchpad/b1/0056.orig.patch.

Compile check: cc1.py with the build's recipes. wuji_cpu.c used bsd/DEVELOPMENT/wuji_cpu.o.json. WujiGpu.c used bsd/DEVELOPMENT/wuji_ufs.o.json
plus gpu_flags (scratchpad/b1/ccgpu.sh). The two C++ files used the IOPlatformExpert recipe. The only warnings are the old ones (Wshadow,
Wsign-conversion at untouched lines). Each __DATA_CONST format was also compiled once as a literal printf/IOLog/uc_log, so -Wformat
checked the argument types. No format warnings.

## Switch

- **wuji-f 0x2000000 = WUJI_F_CPU_STATIC_FLOOR**: turns P4 off and brings back the static floors 11 / 8 with their quiet release and no touch
  boost, exactly as before. The bit is unset in today's 0x42200af, so B1 boots with P4 on.
- Why this bit: no code in wuji-align reads it. It was WUJI_F_SLEEP_NO_SLEEP_IN, a sub-bit of the sleep test, which left the tree when
  0x20 became panel standby. porting.toml line 47 still says "all 32 bits assigned". That counts removed out-of-tree sets (the GPU DCVS
  experiment bits 0x10/0x400000/0x800000/0x8000000/0x10000000/0x60000000/0x80000000 and the sleep bits 0x1000000/0x2000000). I avoided the
  DCVS set because that separate patch may come back. If 0x2000000 is ever reused by mistake, setting it only restores the old floors,
  which is the safe direction.
- P5 has no switch. It is a compile-time default in the safe direction (more throttling).
- No new boot-args.

## Section growth (per object, cc1.py builds before -> after)

| object | __TEXT,__text (lands in __TEXT_EXEC) | __TEXT,__cstring | __TEXT,__const | __DATA (data+bss) | __DATA_CONST,__const |
|---|---|---|---|---|---|
| wuji_cpu.o | 9900 -> 11228 (+1328) | 2363 -> 2141 (-222) | 236 -> 244 (+8) | 416 -> 616 (+200; 32 of it is the weak wuji_touch_frames, which coalesces with TouchProbe's) | 0 -> 908 |
| WujiBattery.o | 7128 -> 7704 (+576) | 552 -> 552 | = | 8 -> 20 (+12) | 271 -> 433 (+162) |
| WujiGpu.o | 55996 -> 56512 (+516) | 13586 -> 13474 (-112) | = | 4984 -> 5040 (+56) | 179 -> 406 (+227) |
| WujiAdrenoUserClient.o | 9184 -> 9736 (+552) | 1231 -> 1173 (-58) | = | 212 -> 728 (+516) | 0 -> 135 |

Net: native __TEXT (the __PRELINK_TEXT hole) shrinks about 384 bytes. Code grows about 3 KB, __DATA about 0.8 KB, and __DATA_CONST
about 1.4 KB. New strings use __DATA_CONST through CPU_LOG / GPU_LOG / UC_LOG / WUJI_LOG, and the converted old lines moved there too.
New per-object state lives outside the C++ classes (as gRing does), so no kalloc_type signature grows.

Headroom in the last kernel.macho (15:48 build), read from its fileset segments:
- native __DATA ends at 0xfffffff00ba04000 and the next retained kext __DATA (Libm) starts at 0xba1c000, so 96 KiB are free. Note:
  native __DATA currently ends 8 bytes short of its 16 KiB page end, so B1 adds one 0x4000 page. That still fits.
- __LASTDATA_CONST ends at 0x7f34000 and the next retained __DATA_CONST is at 0x7f6caa8 (about 226 KiB).
- __KLD ends at 0xb824000 and the __DATA root starts at 0xb834000, so code has 64 KiB.
- The __TEXT hole runs 0x7668000..0x7894960 (0x22c960) and native __TEXT uses 0x219798.
The concurrent BT/Wi-Fi batch adds its own growth on top of this.

## P1: governor lines (USB console, every 60 s, no longer gated)

Probe (once):
```
PANDORA CPU: check: domain 0 level 5 (998 MHz) by fast channel: result 0, firmware level now 5, cpu 0 about 1360 MHz (this measure reads about 1.36 x the clock)
PANDORA CPU: check: domain 1 level 14 (2668 MHz) by fast channel: result 0, firmware level now 14, cpu 6 about 3041 MHz (this measure reads about 1.14 x the clock)
PANDORA CPU: governor: floors follow activity: touch boost 600 ms (domain 0 level 17+, domain 1 level 14+), floors 11 / 8 within 300 ms of a touch or GPU submissions, else none (wuji-f 0x2000000: static floors)
```
(With the bit set: `PANDORA CPU: governor: static floors 11 / 8, no touch boost (wuji-f 0x2000000)`.)

Every 60 s (7 lines, about 1.1 KB a minute):
```
PANDORA CPU: governor: busy per cpu 3 2 2 1 1 1 | 0 0 %
PANDORA CPU: temperature: little 41.2 C (sensor 3), big 39.8 C (sensor 1), gpu 38.0 C (sensor 4), ddr 37.1 C (sensor 11)
PANDORA CPU: governor: domain 0 busy 8% avg 712 MHz requested, level 3 (787 MHz), 412 changes, pdp-readback 255, firmware 3
PANDORA CPU: governor: domain 0 windows 3550: levels 0-5 81%, 6-11 12%, 12-18 7%, 19-22 0%, 23+ 0%; ramp misses 4; firmware under the request 0 of 56 reads (lowest 0); cap -1
PANDORA CPU: governor: domain 1 busy 1% avg 790 MHz requested, level 0 (768 MHz), 60 changes, pdp-readback 2, firmware 0
PANDORA CPU: governor: domain 1 windows 3550: levels 0-5 97%, 6-11 0%, 12-18 3%, 19-22 0%, 23+ 0%; ramp misses 0; firmware under the request 0 of 56 reads (lowest 0); cap -1
PANDORA CPU: governor: activity floors: 3 touch boosts (2% of windows), 5 floor starts (9% at the floor), 89% no floor; thermal 0 cap changes
PANDORA IDLE: ret x average / wfi: 0: 0 x 0 us / 0 1: 0 x 0 us / 0 ... | mode 1, refused 0 (last 0)
```
How to read:
- **avg ... MHz requested**: the time average of the level the governor asked for. It is not a measured clock. The real clock is lower
  whenever the firmware clips.
- **pdp-readback**: the old "limit". It is PERF_LIMITS_GET, which reads 255 (d0) and 2 (d1) once the fast channels run. It limits nothing.
- **firmware N (taken)**: as before. The firmware's level at the tick differs from the request, and the governor adopts it.
- **levels a-b X%**: the share of the minute's 16.9 ms windows spent at each level band. Levels are table indexes: d0 L5 998, L11 1670,
  L18 2496, L22 3033 MHz; d1 L5 1382, L11 2112, L18 3648, L22 4070 MHz. Before B1 an idle minute showed avg 1575-1620 MHz, i.e. almost
  all windows in 6-11. With P4 an idle minute should be mostly 0-5.
- **ramp misses**: windows where the busiest CPU of the domain was at 90 % or more while the domain was below its cap. A few per minute
  is normal: hispeed doubles the clock in the next window. Hundreds in a UI minute mean under-provisioning (jank risk). Thousands in the
  launch storm are expected (cap-bound).
- **firmware under the request K of N reads (lowest L)**: the firmware's level read once a second (N is about 56-60 a minute) and how often
  it was below the request. K > 0 means LMh or another firmware limit is clipping. With P5 this should drop from today's storm to near 0,
  because the OS steps down at 95 C before the firmware's 105 C clamp. A single read right after a raise can be in transit.
- **cap**: the junction thermal cap of the domain (-1 = none).
- **activity floors**: the P4 counters. Touch boosts started and the share of windows in a boost, floor starts and the share at the plain
  floor, and the share with no floor. "thermal N cap changes" counts every cap/core change in the minute, including the ones whose
  THERMAL line was suppressed.
- **PANDORA IDLE**: retention entries / WFIs per CPU. **All zeros are expected in B1**: pandora_idle_wfi is still not called from
  cpu_idle (that is P6, B2), and "mode 1" only means the flag is set. A nonzero count after P6 is the retention residency.

## P4: activity-gated floors and touch boost (sheng model)

Every window (about 16.9 ms):
- touch = `wuji_touch_frames[5]` (TouchProbe.cpp publish count, which moves only while a finger is down and at lift). If it changed:
  boost for 600 ms. d0 floor >= L17 (2361.6 MHz), d1 floor >= L14 (2668.8 MHz), whatever the load.
- GPU = `pandora_gpu_issued()` (WujiGpu.c last fence). If it moved in 2 of the last 4 windows, or a touch came within 300 ms: the old
  floors (d0 L11, d1 L8), still released after 12 quiet windows (<10 % busy).
- Otherwise floor 0 (plain schedutil 1.25x plus hispeed).
- Thermal and body caps still win over every floor.
- Both symbols are weak in wuji_cpu.c (zero / returns 0). The force-loaded libNativeLegacyDisplay.late.a supplies the real ones.
  TouchProbe's array is a tentative (common) definition. ld coalesces it with the weak one into a single object, so the reads and writes
  meet either way.

What to look for: in a quiet minute (screen on, no touch, nothing animating), "no floor" should be 90 % or more and d0 "levels 0-5"
should dominate. In a UI minute, boosts should match the touches. If the UI feels janky, check the boost and floor shares first. If
jank shows up with P4 on, boot with wuji-f |= 0x2000000.

Caveat: if anything submits GPU work every frame while the screen is static (e.g. a console/fb-gpu blit), the frame floor stays on all
the time. "at the floor" near 100 % in an idle minute shows that. The cost is no power win, but nothing breaks.

## P5: thermal

- Step-down at **95.0 C** (was 105.0): every 100 ms a domain with a core >= 95 C gets cap = min(cap, level) - 1. Below 90 C the cap rises
  one level per 100 ms, then is removed.
- Pause (cap 0) at **112.0 C** (DT cpuN-emerg0-cfg, was 118). Hot-unplug stays 114 C / 108 C. GPU 95 C unchanged (it acts only when
  DCVS runs).
- THERMAL lines: at most one every 10th look (about 1 s), plus at once when a core leaves or rejoins. Still at most 400 per boot.
- Expected in the launch storm (60-95 s): little cores plateau around 95-97 C instead of 105.x. d0 caps go to about L19-L23 instead of
  21-22 at 105 C. "firmware under the request" stays near 0. The storm is a little slower.

## P2: power row (every 30 s, from WujiBattery)

The first three cycles still print the full `wuji battery: cycle N (ids qti): status=... uV=... usbuA=... icl=...` lines. Then:
```
wuji power: bat 4456000 uV -90000 uA 7100000 uAh temp 3770 st 4 | usb 5054000 uV 344000 uA icl 1500000 | in 1738 mW bat -401 mW sys 1337 mW | dQ -650 uAh in 30 s (390 mW)
```
- bat: cell voltage, current (uA, **positive = discharging**), charge counter (uAh), raw temperature (as logCycle prints it), status
  (4 full, 1 charging).
- usb: input voltage, input current, input current limit (raw, uA).
- in = usbuV x usbuA. bat = uV x uA (negative: the charger is putting power into the cell). **sys = in + bat** is the system's draw.
  On USB at 100 % the cell still moves (live127 -90 mA, apfs-100 +228 mA), so `in` alone is off by up to about 1 W.
- dQ: change of the charge counter since the previous row. (mW) is the average power the cell gave (+) or took (-) over that span,
  at the current voltage. Unplugged, this is the cleanest average, and the SOCCP keeps counting it while the AP is busy.
- -1 means no reading. `in` is 0 when unplugged.
- Resolution: usbuA moves in about 50 mA steps (about ±0.25 W). Average several rows. For idle W, take the median `sys` over a 3+ minute
  quiet stretch. For UI W, take it over the touch stretch.
- No MAC, serial or identifier data is printed.
- BootLog's LogPower group still needs `log-power=1` (no room on the command line). This row replaces it for B1.

## P3: GPU telemetry

SUBMIT (every 500 submissions, as before; about one line per 2 s while animating at 240 submits/s):
```
[PUGPU] SUBMIT: 20000 submissions, avg 800 us (lock wait 30, lookup 5, ring wait 0, flush 700), max 5200 us, 2 IBs each, flushed 12 KiB each; flush walk 18 BOs, 72000 entries, 18000 page looks each (flushall 1)
```
- avg: the same total as before (from before the kalloc to the end). The rest (allocation, reuse check, framing, ring writes) is avg
  minus the four parts.
- lock wait: time to take gpu_lock. High values mean contention from fence-check traps, the IRQ path or other clients (that argues for
  P10, the status page).
- lookup: the IB -> BO search. ring wait: waiting for ring room (`delay(100)` loop), nonzero only when the GPU is behind.
- flush: the gpu_flush_all walk. If flush > 50 % of avg, do P9 (fewer BOs scanned / SubmitManifest).
- flushed X KiB each: dirty bytes actually cleaned per submission (was MiB, which rounded to 0).
- flush walk: BOs visited, 4 KiB entries iterated and pmap_is_modified() calls per submission. Entries/looks growing over the session
  together with flush time confirms the import-count drift (100 -> 800 us).
- The `wuji gpu: N submits; irq attached ...` line follows as before.

Fence waits (replaces "short fence polls timed out N times", which came about once a second):
```
[PUGPU-UC] client 1 (backboardd) fence waits in 30 s: timeout 0: 28800 (21000 not done), up to 2 ms: 120 (3 timed out), longer: 40 (0 timed out)
```
- Per client, at most every 30 s, counts since its previous line. A client prints only on a WaitFence call, so an idle client stays silent.
- timeout 0: Turnip's retire-sweep "done yet?" checks (dw_wait_fence_raw(fence, 0)). "not done" is how many found the fence still pending.
  This is the trap count the status page (P10) would remove: about 960/s while animating = about 28800 per 30 s.
- up to 2 ms / longer: real waits. "timed out" in "up to 2 ms" was the old counter's other half. Long timeouts still print their own
  `fence ... timeout ... ms (N long waits)` lines (first 20, then every 100th).

## Suggested reading order for the B1 boot (>= 600 s, >= 3 min quiet, plus a UI stretch)
1. `wuji power:` rows: idle sys mW (quiet stretch) vs UI sys mW (touch stretch) vs the 36 s and storm values.
2. Governor lines in the quiet minutes: "no floor" share, d0 levels 0-5 share, avg MHz requested (was about 1600).
3. UI minutes: boosts, ramp misses, and whether the UI felt worse (if so, B2 with wuji-f |= 0x2000000).
4. Storm minute (40-100 s): max temperature, THERMAL lines, "firmware under the request" (should fall from the 30+ "taken" events).
5. SUBMIT split: which part dominates the 0.5-0.9 ms. Fence lines: the zero-timeout rate per client.
