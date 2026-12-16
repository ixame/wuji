# wuji (TB324ZC, SM8850): CPU/GPU frequency status and power analysis

Read-only analysis. Nothing was written to the device, flashed, booted or committed.

Sources:
- `~/code/unixnu/captures/apfs-127-stale-1/console-wuji.txt` (kernel console) and `console.txt` (BootLog slots, every 2 s, 283 slots)
- `<scratchpad>/usb-live127.txt` (live USB replay of a second boot of image 127, with the user using the UI)
- battery lines from all `captures/apfs-9x..127/console-wuji.txt`; `apfs-98-user-1` (an older boot with temperature lines)
- code: `wuji-align/patches/xnu-12377/0011-wuji-sm8850-cpufreq.patch` (`bsd/dev/wuji_cpu.c`, `osfmk/arm/wuji_cpu_idle.c`), `0015`, `0056`; `wuji-align/package/WujiGpu.c`, `WujiGpuPerf.c`, `WujiAdrenoUserClient.cpp`, `WujiWifiProbe.cpp`, `TouchProbe.cpp`, `WujiAudio.cpp`, `WujiBattery.cpp`, `BootLog.c`, `WujiBacklight.cpp`
- references: `refs/data-a-live/xnu/patches/0215-pandora-idle-dpu-probe.patch`, `refs/myron-device/package/MyronCpuPerf.c`, `MyronGpuPower.cpp` (SM8850, A840), `refs/UniXNU-sheng/package/CpuFreqProbe.cpp`

BootLog `t=` is about 36.3 s behind console time. I anchored the two clocks with the backlight requests: console requests 1..300 at 87.8..92.8 s match BootLog `L req=` 28/148/268/301 at t=52..58.

---

## 0. Short answer (中文摘要)

- **CPU 调频：基本正常。** 两个域都走 SCMI fast channel，实测时钟按档位等比例变化。大核并没有被锁在 level 2：`limit 2` 是一个无意义的回读值，同一批日志里固件档位最高到过 26（4.4 GHz）。仍有三个问题：
  1. 开机时 governor 从最高档起步，小核在开机高峰期间到 105 C，被反复降频。这是真实温度，不是传感器错配。
  2. 小核有 1.67 GHz 的下限。空闲时也几乎一直卡在这个下限上（busy 1-2% 时平均 1600 MHz）。
  3. **核心 retention 实际上没有启用。** 日志里写着 "core retention on"，但 `cpu_idle` 并没有调用 `pandora_idle_wfi`，所以每次空闲都只是 WFI。
- **GPU 调频：没有 DVFS。** `pandora_gpu_perf=9` 把 GPU 固定在 500 MHz，DCVS 线程不会启动。另外硬件时钟门控（HWCG）是关着的，也没有 IFPC，所以 GX 一直上电、500 MHz 时钟一直在跑。这样是稳定了，但不是真正解决了。
- **功耗：开机之后没有任何测量。** 电池那一行只在开机时打印 3 次。BootLog 每 2 s 的 `[battery]` 和 `[charger]` 行其实已经写好了，但因为没加 `log-power=1` 被过滤掉了。目前能看到的数据：
  - 开机约 36 s（GPU 还没上电、亮屏）系统约 1.2-1.5 W；
  - 开机高峰（约 40-90 s）至少 4.8-5.5 W。从 Mac 口进来的电流被限在约 1 A × 4.8 V，超出部分由电池补，所以插着线、电量 100% 也会掉电。
  - 估计：UI 静止亮屏约 1.6-2.5 W，操作时约 3-5 W。
- **最大的浪费（按估计影响排序）：**
  1. GPU 常开 500 MHz、HWCG 关；
  2. CPU 只有 WFI、cluster 从不进低功耗，小核卡在 1.67 GHz 下限；
  3. Wi-Fi 每 1 ms 轮询一次（0 个 MSI，约 840 次唤醒/s，约 5% 个核），而且 PCIe 不进 ASPM；
  4. 触摸空闲时每秒读 85 帧（约 2% 个核），触控 IC 处于全速扫描；
  5. 120 Hz 固定刷新、UFS 不进 auto-hibernate、BootLog 每 2 s 写一次盘、USB 串口每 10 ms 轮询一次。
- **可靠测功耗的方法：** 先加 `log-power=1`，并把电池刷新从 60 s 改到 5 s（新 boot-arg）。启动后**拔掉 USB**，在固定场景下跑 10-30 分钟。用 `uAh` 电量计差值和 `uA` 一起算功耗，每次只改一个变量做 A/B。

---

## 1. CPU frequency: what the evidence says

### 1.1 DVFS works on both domains
- Boot check (console 765-776): domain 0 levels 27 / 0 / 5 measured 4945 / 522 / 1360 "MHz". That is 1.363 x 3628, 1.36 x 384 and 1.36 x 998. Domain 1 level 14 (2668 MHz) measured 3041, and the firmware's level 8 (1747 MHz) measured 1991. Both are 1.14 x.
- **"this measure reads about 1.36 x the clock"** is a calibration constant of the dependent-add timing loop, and it differs by core type: 1.36 on cpus 0-5 and 1.14 on cpus 6-7. Because the ratio holds from 384 MHz up to 3.63 GHz, the clocks do follow the levels. The loop retires more than one "dependent add" per cycle on Oryon, so it reads high. This is not a clock error. Divide by 1.36 or 1.14 to read the real clock.
- Both domains use method 2, the fast channel (console 775).

### 1.2 "domain 1 ... level 0 (768 MHz), limit 2": the prime cores are NOT capped
- `limit` is `cpu_get(d, 0x6, 1)`, the first word of PERFORMANCE_LIMITS_GET over the mailbox. Since the fast channels came in, it reads 255 for domain 0 and 2 for domain 1. Patch 0204's own note already says the limits read back nonsense.
- Across every capture with domain 1 rows (156 rows), `limit` is always 2, while the firmware level reads 0, 8, 9, 10, 15, 17-26 (for example "limit 2, firmware 26" 17 times, and "firmware 20 (taken)" 10 times). Level 26 is 4.4 GHz, so the cap is not real. Since 0204, the governor no longer caps at the limit.
- At 399.9 s domain 1 sits at level 0 because it is idle: "busy 3%, busy per cpu ... | 2 2 %". After 12 windows under 10 % busy, the quiet rule drops it to the bottom. At 99.9 s (boot) it ran at 28/26 % busy, avg 2222 MHz. The scheduler does use cpus 6-7.
- Fix: stop printing the meaningless value, or print the boot-time `limits: max/min` (27/0, 30/0) instead.

### 1.3 Thermal: 105 C during 64-88 s, but "temperature: little 44.6 C" at 99.9 s
This is **not a sensor mismatch**:
- Both readings use the same registers: `cpu_temp_max` and `cpu_temp_of` read tsens `0xc22a000` sensors 0-11 (little) and `0xc22c000` sensors 0-3 (big), at `+0xa0 + 4*s`.
- `PANDORA THERMAL` lines are printed only when a cap changes (at most 400 lines). Once the caps return to -1 at 88.4 s, nothing more is printed. The last lines already show the fall: 98.5 -> 92.7 -> 94.2 -> 87.6 C little and 96.1 -> 79.1 C big, within 0.3 s.
- The 99.9 s `temperature:` line is a single snapshot taken 11 s after the load ended. Junction sensors on a 3 nm die cool by tens of degrees within a few seconds.
- The same pattern appears in `apfs-98-user-1`: 105-106 C from 59 to 97 s, then 65.1 C at 100 s and 51.5 C at 700 s.
- Readings never exceed about 106 C, so the CPUCP/LMh firmware is also clamping at its 105 C trip. Our step-wise cap (22-26) oscillates on top of that.

Why it gets so hot: the governor **starts each domain at its top level** (`start at 27`, `start at 26`), right when launchd and SpringBoard start. Domain 0 then averaged **79 % busy at 3351 MHz** for the whole 40-100 s window (`apfs-98`: 93 % at 3308 MHz). The SCMI energy model says the top levels are the least efficient:

| domain 0 level | MHz  | EM power* | MHz per EM-mW |
|---|---|---|---|
| 11 | 1670 | 62.6  | 26.7 |
| 17 | 2362 | 115.7 | 20.4 |
| 22 | 3034 | 196.1 | 15.5 |
| 27 | 3629 | 317.9 | 11.4 |

\* SCMI perf protocol attributes `0x20002`: bits 17:16 = 2, which means the power values are in microwatts per core at 100 % busy. Read the column as mW. Check: 6 x 318 + 2 x 644 mW is about 3.2 W of CPU, plus a base of about 1.2-1.5 W. That gives about 4.5-5 W, which matches the measured boot-storm draw in section 3.

### 1.4 Domain 0 sits at the 1.67 GHz floor even when idle
- The governor floor is level 11 (1670 MHz) unless the busiest CPU of the domain stays under 10 % for 12 consecutive 16 ms windows (`dm->quiet >= 12`).
- With about 450-800 wake-ups per second per CPU (section 4.3), that rarely happens. In `apfs-98` at 700 s: "busy per cpu 1 2 2 2 1 0 | 0 0 %" yet "domain 0 busy 8% avg 1600 MHz, level 11". In 127 at 399.9 s: 28 % busy, avg 1443 MHz, level 11.
- sheng's `CpuFreqProbe.cpp` handles the same problem differently. It keeps a touch boost, a frame floor driven by GPU submit count, and "lower only after 12 windows under 10 %". The P domains get a floor only during a boost.
- The governor thread itself is cheap. It does not appear in BootLog's top kernel-thread list, so it uses well under 12 ms per 10 s.

### 1.5 Core retention is not active (dead code)
- `pandora_idle_start` prints "PANDORA IDLE: core retention on (DT "ret" 0x4 ...)" (console 39.638). However, `pandora_idle_wfi` is **never called**:
  - wuji's patch 0011 adds `osfmk/arm/wuji_cpu_idle.c` but not the `osfmk/arm64/cpu.c` hunk from data-a-live 0215 that replaces `__builtin_arm_wfi()` in `cpu_idle`;
  - no wuji-align patch references `pandora_idle_wfi`;
  - every built tree's `osfmk/arm64/cpu.c` (`UniXNU/out/wuji/...`, `out-aes/...`) has 0 matches.
- `pandora_idle_log` is never called either, because `pandora_perfctl_log` is an inline stub in wuji. So no "ret x average / wfi" line ever appears.
- PSCI 1.1 supports OS-initiated mode ("CPU_SUSPEND features 0x3"). The cluster and system states (`ret-pll-off 0x1000054`, `apps-pc 0x200c354`) are unused, so every idle core does plain WFI and the clusters never enter LPM. Under Gunyah, a VM's plain WFI is the shallowest state. Deeper states are reached through the VM's PSCI CPU_SUSPEND requests, which Gunyah aggregates. This is an inference: the A/B test in section 6 will confirm or refute it.

---

## 2. GPU frequency: fixed, no DVFS

- `pandora_gpu_perf=9` gives "HFI GX vote 500 MHz, 2136718 KBps" (perf index 9, bus index 1) once at level 8. In `WujiGpu.c` (around line 4828), `PE_parse_boot_argn("pandora_gpu_perf")` being present skips `gpu_dcvs_thread`. So:
  - there is no DCVS;
  - there is no "[PUGPU] DCVS"/"GMU:" line in 127;
  - the GPU thermal cap (`pandora_gpu_thermal_top`, written by `cpu_thermal`) has no effect, because only DCVS reads it. This is harmless at 62-69 C.
- History, from memory and captures:
  - DCVS crossing the 500/578 MHz boundary hard-reset the tablet (apfs-71..84), even with ACD (apfs-80..88: "ACD: AOSS told, FEATURE_CTRL ACKED");
  - DCVS at 500 MHz or below ran in apfs-89..92, but apfs-92 died at 1567 s;
  - fixed 500 MHz ran for 1800 s (apfs-93), so it became the config. Later notes link the silent resets to a GPU client closing, so DCVS may not have been the cause.
- Power side (`WujiGpu.c`):
  - "ACD and IFPC stay off" (line 71), so the GX rail never collapses;
  - "hardware clock gating left off (GBIF_CX_CONFIG bit 0 cleared, a8xx_set_hwcg(false))" (lines 3897 and 4085). Upstream Linux has no A840 HWCG table, and myron says the same. With HWCG off, the GPU's clock tree toggles at 500 MHz all the time, even with no work queued. KGSL (Android) does have the gen8 HWCG register lists.
- The GPU interrupt works: "wuji gpu: 500 submits; irq attached 1: 499 (fences 499 ...); waits slept 438, missed 1" (console 1786).
- **"[PUGPU-UC] client N short fence polls timed out ~100k times"**: this counts user-client `WaitFence` calls with `timeout_ns <= 2 ms` that returned ETIMEDOUT (`WujiAdrenoUserClient.cpp:643-652`).
  - In the live boot it reached 99,001 by 686 s, at about 1000 per second while the UI animates (for example 343.55 -> 344.59 s), against about 240 submits/s. Roughly 4 per submit.
  - With the interrupt on, the kernel side sleeps; it does not spin. But the counter mixes zero-timeout "is it done?" probes, which return at once, with 1-2 ms waits that expired. These two cases mean different things: a plugin polling loop, or a GPU taking more than 2 ms per frame at a fixed 500 MHz.
  - Log a histogram (timeout 0 vs >0) before concluding either way.
- **SUBMIT avg 535-800 us** (live 297-369 s and 655-687 s) with "flushall 1". At about 240 submits/s that is 13-19 % of one core spent in submit, mostly cache maintenance for non-coherent imports (no hardware IO coherence under Gunyah). This is CPU power that is spent only while the UI animates.

---

## 3. Measured power (everything that exists)

`WujiBattery.cpp` refreshes every 60 s but logs only cycles 1-3 (`kLoggedCycles = 3`). Sign convention: `uA` > 0 means the battery is discharging (`native_battery_raw[6]`). `status=4` means full and `status=1` means charging. `usbuA` moves in about 50 mA steps, so its resolution is roughly ±0.25 W.

| when (console) | state | USB in | battery | system estimate (eta about 0.9) |
|---|---|---|---|---|
| about 36.0-36.4 s, cycle 1, status 4, cool (27-31 C); 15 boots | display on (backlight 393/fff), GPU GX not yet on (GX ON at 36.2-36.7 s), Wi-Fi/touch not started, CPUs at bootloader levels | 5.04-5.07 V x 294-344 mA = 1.49-1.74 W | charging 20-90 mA (0.1-0.4 W into the cell) | **about 1.2-1.5 W** |
| apfs-97/98, about 36-37 s, warm (44-45 C) | same, right after a previous boot | 5.0 V x 325-494 mA | **discharging 123-301 mA** | about 2.0-2.8 W |
| 37.7-64 s, cycles 2/3 (governor check at level 27, launchd/SpringBoard storm) | boot storm | 4.77-4.82 V x **991-1041 mA** (sagging from 5.06 V: the source is at its limit) | from charging 141 mA to **discharging 228 mA** | **about 4.0-5.3 W, input-limited** |
| apfs-96/99/101/108, status 1 (cell not full) | the same with real charging | 4.71-4.78 V x 1.04-1.19 A | charging 0.37-0.83 A | input fully used |

Conclusions:
- usbtype=1 is an SDP or computer port. icl=1.5 A, but the input stops at about 1 A at 4.8 V, so **about 4.5-4.8 W is the most the cable delivers**. Anything above that drains the battery even at 100 % plugged in, and the boot storm does.
- **No reading exists after about 64 s**, so idle and interaction power are estimates.
- BootLog already composes `[battery]` (`st pct mv ma temp ...`) and `[charger]` (`mv ma icl fcc ...`) every 2 s (`BootLog.c:2160-2226`). Their tags (`battery`, `charger`, `thermal`, `cpu`, `gpu dcvs`, `clocks`) belong to group `LogPower`, and `log_groups_filter` drops that group unless the boot-arg **`log-power=1`** is set (`BootLog.c:2813-2860`). The 127 args have `log=1 log-sys=1 log-audio=1` but no `log-power`. That is why 283 slots contain `[usb]` but no `[battery]`. Note that `[usb]` is composed in the same block but is not a power tag.

---

## 4. Where the power goes: ranked wasters with evidence

Estimates assume steady UI idle: screen on, backlight 16/fff (`L ... lvl=16`, faded from 0x209 to 0x11 at 87.8-92.8 s), Wi-Fi not associated, no audio playing.

| # | waster | evidence | estimated cost | confidence |
|---|---|---|---|---|
| 1 | **GPU always on at 500 MHz, HWCG off, no IFPC** | fixed vote; `GBIF_CX_CONFIG` bit 0 cleared; "IFPC stay off"; no DCVS | 0.2-0.6 W at idle (clock tree at 500 MHz, GX at about LOW_SVS_L1 with no collapse) | medium; measure with A/B |
| 2 | **CPUs: WFI only, clusters never LPM, domain 0 held at 1.67 GHz** | retention hook missing (section 1.5); floor (section 1.4); `[idle] enter` 450-750/s on cpus 0-3 and 200-370/s on cpus 4-7 at 300-560 s | 0.15-0.4 W | medium |
| 3 | **Wi-Fi worker polling every 1 ms with no interrupt ever** | "0 MSIs so far"; "worker rounds 25,1xx per 30 s" (about 840/s); "cpu-ms 1400-1530 per 30 s" (4.7-5.1 % of a core); KC `wifi` 493 ms/10 s average; "frames 0"; `WujiWifi.c:519` "no ASPM until MHI PM exists" (PCIe stays in L0) | 0.05-0.2 W, plus it keeps domain 0 off its quiet floor and cpu1 waking about 840 times/s (cpu1 shows the highest idle-entry rate, 700-840/s) | high for CPU and wakeups; medium for watts |
| 4 | **Touch reads 85 frames/s with no finger** | "wuji touch: 1700 frames / 20 s, 0 contacts"; loop: IRQ level checked every 4 ms, frame read then `IOSleep(8)`; BootLog KC `tdc` 200 ms/10 s (2 % of a core), first seen in the window right after touch starts (console 56-58 s) | 0.03-0.1 W (controller in full-rate scan, SPI/GPI DMA, CPU) | medium (`tdc` is unnamed; the timing points to touch) |
| 5 | **Display fixed at 120 Hz (cmd mode)** | `vsync=120 vsync-fixed=1` | panel/DDIC/DPU at 120 Hz vs 60 Hz: about 0.1-0.2 W; backlight at 16/4095 is negligible now but would dominate at user brightness (about 1 W near max) | medium |
| 6 | Boot-storm frequency policy | starts at top level; 79-93 % busy at 3.3 GHz for 60 s; 105 C | about 2-3 W extra for about 60 s per boot (energy, heat, input limit exceeded) | high |
| 7 | GPU submit cache flushes and fence polling during animation | SUBMIT avg 535-800 us at about 240/s; about 1000 short-poll timeouts/s | 13-19 % of a core while animating (about 0.1-0.3 W at domain 0 mid levels) | medium |
| 8 | UFS link never enters auto-hibernate; BootLog writes a 4 KB slot every 2 s | patch 0006: "auto-hibernate off"; `rounds=283` over 564 s | 0.02-0.1 W | low-medium |
| 9 | Debug pollers (test configuration only) | USB CDC serial "polls 30000" per 300 s (100/s); SOCCP doorbells 1 ms for 30 s then 20 ms; buttons 20 ms then 50 ms; audio link 250 ms idle (2 ms only while playing); `wuji-audio` 3655 ms of CPU in one 10 s window during audio bring-up (console 105-130 s) | small at steady state | high |

Not wasters: the audio service is idle at steady state (`[audio] sent=0 starts=0`, 250 ms link polls). The PANDORA governor (62 rounds/s) does not show in the top kernel threads.

**Overall estimate:**
- UI idle (screen on, dim): **about 1.6-2.5 W**;
- UI interaction (animations at 240 submits/s, domain 0 at 15-28 % busy): **about 3-5 W**;
- boot storm: **4.8-5.5 W or more**, measured, input-limited.

A stock SM8850 tablet idles screen-on at a similar brightness at well under 1 W, so roughly 1 W is recoverable.

### 4.1 Kernel CPU at steady state (BootLog, t >= 150 s, 209 rows)
Average 762 ms of kernel-thread CPU per 10 s (about 7.6 % of one core):
- `wifi` 493 ms
- `tdc` 200 ms
- `t10e` 12 ms
- `te2` 6 ms
- `buttons` 4 ms
- `boot_log` 4 ms
- `t8b2` 3 ms

### 4.2 Wake-up rate per CPU (BootLog `[idle] enter`, per second)
| t (BootLog) | cpu0 | cpu1 | cpu2 | cpu3 | cpu4 | cpu5 | cpu6 | cpu7 |
|---|---|---|---|---|---|---|---|---|
| 150 | 518 | 819 | 711 | 661 | 502 | 333 | 344 | 266 |
| 300 | 469 | 722 | 645 | 655 | 384 | 218 | 260 | 183 |
| 550 | 445 | 740 | 652 | 606 | 420 | 244 | 370 | 230 |

A real idle system would be tens per second per CPU. The known periodic sources add up to about 1,450 timer wake-ups/s:
- Wi-Fi: about 840/s
- touch: about 250 IRQ checks plus 85 reads per second
- USB serial: 100/s
- governor: 62/s
- SOCCP: 50/s
- buttons: 20-50/s

---

## 5. Fixes, in order of value vs risk

1. **Make power measurable first (no behaviour change).**
   - Add `log-power=1`. The kernel args are at about 991/1000 bytes, so either fold it into a `wuji-f` bit that sets `log_group_on |= 1 << LogPower`, or drop an unneeded argument.
   - Add `wuji-battery-refresh-ms=N` (default 60000) to `WujiBattery.cpp` `kRefreshMs`, and use 5000 for power runs.
   - Add one compact row every 30 s (WUJI_LOG):
     `wuji power: t=.. bat uV uA(dis+) uAh temp st | usb uV uA icl | d0 busy% avgMHz lvl | d1 .. | gpu MHz busy% | bl lvl | wake/s c0..c7 | top kthreads`
     The `uAh` charge counter turns the deltas into average power with no sampling error.
   - Name the unnamed kernel threads (`thread_set_thread_name` for touch, governor and Wi-Fi) so the KC rows are readable.
2. **Hook the core-retention idle.** Port data-a-live 0215's `osfmk/arm64/cpu.c` hunk: in `cpu_idle`, call `pandora_idle_wfi(cpu_data_ptr->cpu_number, cpu_data_ptr->rtcPop)` in place of `__builtin_arm_wfi()`, under `#if 1 /* wuji */`.
   - Keep the `pandora_idle=0` escape and the existing auto-fallback after 8 refusals.
   - Call `pandora_idle_log()` with the 60 s governor line.
   - This is low risk: state 0x4 is a standby state with no context loss and no local-timer stop. myron, on the same SoC, carries the same design.
   - Later: OS-initiated cluster states (`ret-pll-off`, `apps-pc`). These are higher risk and need the PSCI domain hierarchy.
3. **GPU idle power.**
   - (a) Enable HWCG with the gen8 A840 table from msm-kgsl. This is the biggest likely win and does not touch DVFS.
   - (b) Log GPU busy % every 10 s even with a fixed vote. The XO0 busy counter is set up only in `gpu_dcvs_thread`; set it up at level 14 too. This shows whether 500 MHz saturates (the short-poll pattern suggests it might).
   - (c) Once the "reset after a GPU client closes" bug is fixed, re-try DCVS capped at 500 MHz (`pandora_gpu_perf_max=9`, idle back to 222 MHz after 80 ms) for idle savings.
   - (d) IFPC much later.
4. **Wi-Fi worker back-off.** While `!msiTrusted()`, there is no link, no scan and nothing queued, so poll every 10-20 ms instead of `IOSleep(1)`. Poll fast again on activity or a user request, the way `ButtonProbe` drops from 20 ms to 50 ms. This saves about 5 % of a core and about 800 wake-ups/s. Fixing MSI delivery (the Gunyah route) removes the polling entirely. Then ASPM L1.
5. **CPU governor policy.**
   - Start at the floor, not at the top.
   - Make the 1.67 GHz floor conditional on recent touch or GPU submits (sheng's touch boost and frame floor), not "unless 12 quiet windows".
   - Add an efficiency cap for sustained load, for example domain 0 at level 20-22 after more than 2 s at 90 % or more, with the top levels only for bursts. This cuts the boot-storm heat and keeps it under the 105 C trip, avoiding the cap oscillation.
   - Fix the `limit` print.
6. **Touch.** Read a frame only on an IRQ edge, or raise the idle wait to 16 ms (pudding's value), and put the controller in its idle-scan mode when there have been no contacts for N seconds. This saves about 2 % of a core and the controller's full-rate scan.
7. **Display.** Test `vsync=60` (or a variable rate when idle) for the panel/DPU difference.
8. **Storage and logging.** UFS auto-hibernate (AHIT, as Linux does), a BootLog period of 10 s for power runs, the USB serial console off for power runs.

---

## 6. How to measure power reliably

1. **Unplugged is the only clean mode.**
   - `fastboot boot` needs the cable only to send the image. After the lock screen, unplug and leave the tablet in a fixed scenario for 10-30 min, then return to Android and pull `log.bin` as usual.
   - BootLog survives on UFS, so `[battery]` rows at 2 s plus the 30 s power row give `P = uV x uA` directly, with `uA > 0` meaning discharge.
   - Compute the average from the charge counter: `P_avg = dUAh x V_avg / dt`.
   - Discard the first 2 minutes after the boot storm.
2. **If the live USB console must stay connected:** the input stops at about 1 A, and `usbuA` has about 50 mA resolution.
   - Either clamp the input with the existing `usb-sdp-ma=100`. It is a charger write, but reverts on reboot. The battery then carries almost the whole load: `P_sys ≈ V_bat x I_bat + V_usb x I_usb`.
   - Or use an inline USB-C power meter and add the battery term from the log. With the cell full, the charger still moves ±0.1-0.2 A in or out (section 3), so input power alone is wrong by up to 1 W.
3. **Fixed scenarios.** Use the same backlight level, set once (for example 0x200), Wi-Fi state fixed, no audio, tablet at the same starting temperature (cool for 10 min):
   - S1: lock screen, still
   - S2: home screen, still
   - S3: scripted swipes (the existing autoswipe) for 2 min
4. **A/B toggles, one per run** (batching only toggles that do not affect each other):
   - `pandora_gpu_perf=1` (160 MHz) vs `9` (500 MHz): bounds the GPU idle term
   - the retention hook on vs `pandora_idle=0`
   - Wi-Fi start off (wuji-f) vs on
   - `pandora_cpu_fix0=0` (domain 0 pinned at 384 MHz) vs the governor: bounds the floor cost
   - `vsync=60` vs `120`
   - touch off vs on
5. **Report per run:**
   - mean and p95 power over a 10 min window;
   - wake-ups/s per CPU;
   - domain 0 and domain 1 average MHz;
   - GPU busy %;
   - maximum junction temperature.

---

## 7. Answers to the specific observations

| observation | explanation |
|---|---|
| "governor: domain 0 ... start at 27" | By design, the governor starts each domain at its sustained top level. This causes the boot-storm heat. Change it to start at the floor. |
| thermal "105.1 / 103.5 C", caps 22-26 at 64-88 s, vs "40-44 C" at 99.9 s | The same sensors are read. The cores really hit about 105 C under 79-93 % load at about 3.3 GHz. THERMAL lines print only on a cap change, so the 11 s cool-down to 44 C is not logged. The firmware also clamps at about 105 C. |
| 399 s "domain 1 busy 3% ... level 0 (768 MHz), limit 2" | The prime cores are idle (2 %), so the quiet rule puts them at level 0. `limit 2` is a bogus LIMITS_GET readback: the firmware levels reach 26 with the same "limit 2". There is no cap. |
| "domain 0 level 11 1670 MHz" | This is the governor floor. Domain 0 stays near it even at 1-8 % busy. |
| "this measure reads about 1.36 x the clock" | A calibration constant of the add-chain timer on cpus 0-5 (1.14 on cpus 6-7). The clocks are fine. |
| "HFI GX vote 500 MHz, 2136718 KBps" | A fixed vote (`pandora_gpu_perf=9`). There is no DVFS, no IFPC, and HWCG is off. |
| "[PUGPU-UC] short fence polls timed out ~100k" | About 1000/s during animation (about 4 per submit at about 240 submits/s). These are user-client waits of at most 2 ms (possibly zero-timeout probes) that expired. The kernel sleeps on the GPU interrupt (which works); split the counter by timeout to know whether the GPU is the bottleneck. |
| SUBMIT avg 535-800 us | CPU cost of the per-submit flush (no IO coherence): 13-19 % of a core while animating. |
| usbuV=4782000 usbuA=1041000, battery 100 % | About 5 W in at the input limit during the boot storm; the cell supplies or absorbs the rest (-141 to +228 mA). This is not an idle figure. The only quiet-ish reading (36 s, before GPU/Wi-Fi/touch) is about 1.2-1.5 W. |
