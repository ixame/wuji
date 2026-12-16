# wuji CPU/GPU 频率与功耗：对三份审计的反驳核查，以及下一步计划

Read-only. Inputs: perf-cpu.md, perf-gpu.md, perf-power.md (same scratchpad), usb-live127.txt, captures/apfs-*/console*.txt,
wuji-align patches 0011/0015, package/WujiGpu.c, WujiAdrenoUserClient.cpp, WujiWifiProbe.cpp, TouchProbe.cpp, WujiBattery.cpp,
the built xnu tree (UniXNU/out/wuji/.../.cache/xnu-work), refs (pudding, sheng, data-a-live), wuji DT (captures/wuji-gpu/wuji.dts).
Nothing was written to the device.

---

## 0. 给用户的简短结论（白话版）

**CPU 调频：基本正常，但策略偏费电。**
- 两组 CPU（6 个小核、2 个大核）都能按要求换挡，从 384 MHz 到 3.6 GHz / 4.4 GHz 都能到，没有被锁频。
  日志里的 "limit 2" 只是一个没有意义的读数，大核并没有被限制在第 2 档。
- 问题 1：小核平时最低也停在 1.67 GHz，几乎不降下来。所以即使什么都不做，小核也开在 1.6 GHz 左右，这部分电是白耗的。
- 问题 2：开机后约 1 分钟里，6 个小核一起冲到 3.3-3.6 GHz，芯片温度到 105 °C（真实温度，不是传感器读错）。
  到这个温度后，芯片固件自己会降频，日志里也能看到固件实际给的档位比系统要的低。开机结束后会降回 40 °C 左右。
- 问题 3：没有"手指一碰就先提速"的机制，现在流畅只是靠上面那个 1.67 GHz 的保底撑着。

**GPU 频率：固定在 500 MHz，没有调频。**
- 这是有意这样设的：以前试过让 GPU 自己调频，结果一到 578 MHz 以上平板就会重启，所以先锁在 500 MHz。
  能用，也稳定（最长跑过 1800 s），但两头都不理想：
  - 空闲时 GPU 也一直开着 500 MHz，硬件时钟门控和 GPU 断电都没开，白白耗电；
  - 同时给内存带宽投的票偏低（2.1 GB/s，比 Android 对这一档的最低值还低）。
- 动画时每一帧提交要花 0.5-0.9 ms 的 CPU 时间，主要是在检查要不要刷缓存（大部分情况下最后什么都没刷）。

**功耗：开机后还没有真正量过。** 原因是电池驱动只在开机时打 3 行日志。
- 实测的只有开机阶段：
  - 刚亮屏、GPU 和 Wi-Fi 还没启动时（36 s）：约 1.3-1.5 W；
  - 开机高峰：约 4.8-6.6 W。插着线、电量 100% 时电池偶尔也会往外放电。
- 平时亮屏待机和操作时的功耗只是估算：待机约 1.5-2.5 W，滑动和动画时约 2.5-4 W。
  这些是推算出来的，不是测出来的，下一次开机会加上每 30 s 一行的功耗日志，测完才有真实数字。
- 最大的几个浪费点，顺序是估计的：
  1. CPU 空闲时没有进入低功耗的休眠状态，相关代码写了，但从来没被调用；
  2. 小核保底频率太高；
  3. GPU 常开 500 MHz；
  4. Wi-Fi 每 1 ms 轮询一次（还没连网，却占掉约 5% 的一个核）；
  5. 触控在没有手指时每秒也读约 85 帧。

内存先不扩，照你说的办。以下改动都可以在后台慢慢推进。下一次测试开机可以和"设置里的 Wi-Fi/蓝牙"以及"音频服务"的修复一起测，
只加日志和低风险的改动，见第 3 节。

---

## 1. Adversarial check: what holds, what does not

Verdicts: CONFIRMED = re-checked against raw log/code; PLAUSIBLE = consistent but not proven; REFUTED / CORRECTED = evidence says otherwise.

### 1.1 CPU audit (perf-cpu.md)

| Claim | Verdict | Evidence |
|---|---|---|
| Both domains switch via SCMI fast channel; levels respond | CONFIRMED | live127 l.766-775: d0 msg7 then fast channel; d1 ignores msg7 (stays 8), follows fast channel (L14 -> fw 14). |
| "The firmware runs whatever level is asked" | **REFUTED under load** | Only true in the cold probe. Across captures, 30+ governor lines show `level 26 ... firmware 17-24 (taken)` (d1) and `level 27 ... firmware 24-26 (taken)` (d0), e.g. apfs-63 145 s, apfs-56 137 s, apfs-69..82 ~99 s. The firmware (CPUCP/LMh) delivers less than requested during load. The governor then overwrites its own level with fw (`taken`), which inflates "changes". |
| "avg MHz" = actual clock | **CORRECTED** | `khz_sum += dm->khz[dm->level]` (0011 l.~772): it is the time-average of the *requested* level, not a measurement. Boot-storm "3.3-3.46 GHz" and idle "1575-1620 MHz" are requests; real clocks under LMh are lower. |
| 1.36x is a loop calibration factor, d1 is 1.14x | CONFIRMED (mostly) | d0 L27 3628->4945 (1.363), L5 998->1360 (1.362); d1 L14 2668->3041 (1.140). But live127 d0 L0 384->472 = 1.23x, so "exactly linear" is overstated at the bottom (20 ms window plus transition). |
| "limit 2 / 255" is meaningless | CONFIRMED | 168 of 168 d1 lines read limit 2, while d1 fw readback reached 17-26. |
| 105 C is real; the 40 C line is a later snapshot | CONFIRMED | Same tsens registers (cpu_tsens[] used by both cpu_temps and cpu_thermal). Last THERMAL line 88.376 s (86.8 C, caps off); the 99.903 s line is 11.5 s later. |
| 105 C plateau = firmware LMh clamp | PLAUSIBLE, now better supported | The OS trip is also 105.0 C (T_HAL 1050), so the plateau alone could be the OS loop. The fw<request `taken` lines are independent evidence that the firmware throttles. |
| Log gating bug (`round < 4000 \|\| round % 1250 < 125`) | CONFIRMED | round counts ~16.9 ms windows. 60 s = ~3550 rounds, so ticks land in [0,125) mod 1250 only every ~6-10 ticks. live127 printed 99.9 s and 399.9 s only. busy/khz sums reset every tick regardless. |
| Static floor rarely releases | CONFIRMED (code + idle captures) | quiet needs busiest-of-6 < 10 % for 12 windows. live127 UI minute: d0 avg (requested) 1443 < 1670, so it released ~18 % of the time there. |
| Domain 1 at L0 768 MHz at rest | CONFIRMED | live127 399.9 s d1 level 0, fw 0. |
| "short fence polls ... ~165/s" | **REFUTED** | 47001 at 340.4 s -> 57001 at 350.8 s = ~960/s during animation (the GPU audit's number is correct). |
| "Battery full, so USB input ~= system power" | **REFUTED** | Battery current is not zero at 100 %: live127 -90/-34 mA (charging); apfs-97/98/100 +50..+228 mA (discharging). Error up to ~1 W. |
| "icl 1.5 A, so ~7.5 W input ceiling" | PLAUSIBLE only | Most samples sit at 991/1041 mA, one (apfs-100 39.86 s) at 1341 mA @ 4.66 V. The real ceiling is unknown. |
| kern.unixnu_cpufreq returns ENOTSUP | CORRECTED (minor) | WujiSourceDefaults.c gives a *weak definition* returning 0, so the pointer is non-null. BootDiagExport most likely returns an empty result, not ENOTSUP. Either way: no data. |
| No touch/frame boost, SMP single cluster, perfctl stubbed | CONFIRMED | "8 CPUs in 1 clusters, type 0"; `static inline void pandora_perfctl_log(void) {}`. |
| Energy model ratios (L27 = 2.3x L11, 1.5x L21 per cycle) | CONFIRMED | attributes 0x20002 means flags 0x2 (microwatts). L11 62563/1670 = 37.5, L21 169225/2899 = 58.4, L27 ~87.6 uW/MHz. |

### 1.2 GPU audit (perf-gpu.md)

| Claim | Verdict | Evidence |
|---|---|---|
| Fixed 500 MHz, DCVS thread not started with pandora_gpu_perf | CONFIRMED | WujiGpu.c 4828: `if (u && !PE_parse_boot_argn("pandora_gpu_perf", ...))` gates kernel_thread_start(gpu_dcvs_thread). So: no busy %, no GPU thermal cap. |
| BW vote index 1 (2.14 GB/s) below DT bus-min 2, bus-freq 3 for 500 MHz | CONFIRMED | DT pwrlevels with gpu-freq 0x1dcd6500: bus-min 2, bus-freq 3, bus-max 5, level 0x50. gpu_level8 uses `bwi = 1` unless pandora_gpu_bw is set. gpu_opp_bw[8] = 3. No capture ever ran with BW > 1. |
| "Composition is likely DDR-starved" | **UNPROVEN** | No frame-time, GPU-busy or stall evidence. Raising the fixed DDR vote is also a constant idle power cost. Treat it as an A/B, not a fix. |
| SUBMIT 535-934 us is the gpu_flush_all walk | **PLAUSIBLE, not proven** | t0 is taken *before* lck_mtx_lock(&gpu_lock), and the timed span also includes the ring-room wait loop (`delay(100)`, up to 10000 tries) and per-IB lookup over GPU_MAX_BOS. So the number includes lock contention (fence-poll traps, IRQ path) and ring waits. Part of the 90 s -> 340 s growth is also the CPU clock: ~3.3 GHz requested at 90 s vs ~1.4-1.7 GHz at 340 s, about 2x. |
| "flushed 0 MiB each" means nothing is flushed | **REFUTED** | It is `gpu_stat_flushed / 500 >> 20`, an integer MiB *average per submit*. Anything under 1 MiB/submit prints 0. |
| "Jump to next 16 KiB page removes ~3/4 of the work" | **REFUTED (overstated)** | The `pn == seen` check already skips the extra three 4 KiB entries with a cheap `continue`. The cost is the one pmap_is_modified() per 16 KiB page (plus pmap_valid_address per entry). Skipping entries saves little. Real savings need fewer BOs scanned (manifest or per-BO CPU-mapping flag). |
| Short fence polls are Turnip timeout-0 retire checks | PLAUSIBLE | The counter (WujiAdrenoUserClient.cpp 646-651) counts every WaitFence timeout with `timeout_ns <= 2 ms`, so it mixes 0-timeout checks and real ≤2 ms waits. It is also one static counter for all clients ("client N" is just the last caller). Rate ~960/s = 4 per submit at 240 submits/s is confirmed. |
| 578 MHz is SVS (0x80), not NOM (0x100) | CONFIRMED | RPMh ARC: LOW_SVS 0x40, LOW_SVS_L1 0x50, SVS 0x80, NOM 0x100. The code comment "NOM boundary" is a misnomer. A useful lead for the reset hunt. |
| HWCG off, no IFPC, OOB GPU_SET held | CONFIRMED | WujiGpu.c 4085 `gw(0x3c00, gr(0x3c00) & ~1u)`. |

### 1.3 Power audit (perf-power.md)

| Claim | Verdict | Evidence |
|---|---|---|
| Core retention is dead code (pandora_idle_wfi never called) | CONFIRMED | Built tree .cache/xnu-work/osfmk/arm64/cpu.c has plain `__builtin_arm_wfi()`; the only file mentioning pandora_idle_wfi is wuji_cpu_idle.c. data-a-live 0215 carries the cpu.c hunk (l.462-483), which wuji's 0011 dropped. The "core retention on" log line is misleading. |
| Wi-Fi worker polls 1 ms forever, ~840/s, ~5 % of a core | CONFIRMED | WujiWifiProbe.cpp 776 `else IOSleep(1)` until msiTrusted. live127: "worker rounds 25236 ... cpu-ms 1425 ... frames 0 interrupts 0" per 30 s = 841/s, 4.75 %. ASPM off (WujiWifi.c 519). |
| Touch reads ~85 frames/s with no finger | CONFIRMED | live127 "175 frames / 2 s, 0 contacts"; TouchProbe idle path IRQ check every 4 ms, `IOSleep(8)` after a frame. |
| "Raise idle wait to 16 ms (pudding's value)" | **REFUTED** | TouchProbe.cpp comment: "idle 8 ms (pudding), not 16: a new touch waited up to 16 ms for its first frame". 8 ms *is* the pudding value, chosen for first-touch latency. |
| USB input stops at ~1 A, so ~4.5-4.8 W is the most the cable delivers | **REFUTED (overstated)** | apfs-100 39.86 s: 4.661 V x 1.341 A = 6.25 W in, plus the battery discharging 73 mA. Most samples quantize to 991/1041 mA. icl reads 1.5 A. |
| Governor starting at top level causes the boot-storm heat | **REFUTED** | "start at 27" only affects the first ~4 windows (~66 ms at 39.9 s). The 105 C events are at 64-88 s, driven by load (busiest core 78 % avg) plus the hispeed jump to top. Starting at the floor changes nothing measurable. A ceiling or OS trip does. |
| "6 x 318 + 2 x 644 mW ≈ 3.2 W CPU" during the storm | **OVERSTATED** | Per-CPU busy averaged 36-45 % (d0) and 27-28 % (d1) over 40-100 s, and the firmware delivered lower levels than requested. Roughly 1.5-2.5 W of CPU is more realistic. |
| Boot storm 4.0-5.3 W | CONFIRMED, widened | live127: 4.98 W in, battery +0.15 W charging, about 4.8 W. Other boots: up to 6.25 W in + 0.33 W out, about 6.6 W. Range: **4.8-6.6 W**. |
| 36 s: 1.2-1.5 W | CONFIRMED | 5.054 V x 0.344 A = 1.74 W, minus 90 mA x 4.51 V = 0.41 W into the cell, about 1.33 W. |
| "Stock SM8850 tablet idles under 1 W; ~1 W recoverable" | UNVERIFIED | No source. Keep it as a target, not a finding. |
| BootLog power rows need log-power=1; kernel args nearly full | CONFIRMED | live127 boot-args contain no log-power. Args are ~990/1000, so new switches must go into `wuji-f` bits (WujiUsb/WujiDpu/WujiWifi/WujiUiProbe already parse it). |

### 1.4 Cross-cutting constraints the audits under-weighted
- **Code-size budget:** the native __TEXT hole is full (memory 2026-12-16). Package drivers (WujiGpu.c, WujiBattery.cpp) must keep new strings in __DATA_CONST (WujiLog.h). XNU-side changes (wuji_cpu.c via 0011/0015) are not under that limit.
- **Reset history:** any change that restarts gpu_dcvs_thread or changes the GPU corner revisits the GPU-client-exit / >500 MHz reset class (apfs-71..92). Keep those out of the Wi-Fi/BT/audio batch.
- **No power ground truth yet:** every "W saved" in the audits is an estimate. Ship the telemetry first.

---

## 2. Prioritized plan

Impact: S = smoothness, B = battery/heat. Risk: hang or reset risk, not effort.

| # | Change | Impact | Risk | When |
|---|---|---|---|---|
| P1 | **Governor log fix**: print every tick when interval ≥ 10 s (drop the `round` gate). Per-domain factor text (d0 1.36x, d1 1.14x). Relabel "limit" as `pdp-readback`. Add per-tick counts: `taken` events (fw < request), windows at each level band (≤L5, L6-11, L12-18, L19-22, L23+), ramp misses (busy ≥ 90 % below cap). Call pandora_idle_log() each tick. | diagnosis | none | **Batch B1** |
| P2 | **Power row every 30 s**: WujiBattery logs every refresh (refresh 30 s) instead of cycles 1-3: `bat uV uA(dis+) uAh temp st | usb uV uA icl`. Compute `P = usbuV*usbuA + uV*uA`. Use the uAh delta for averages. Optionally turn on BootLog's LogPower group through a wuji-f bit instead of `log-power=1` (no arg room). | diagnosis (answers "功耗如何") | none | **Batch B1** |
| P3 | **GPU telemetry**: split SUBMIT into lock-wait / lookup / ring-wait / flush (us) plus BOs and pages scanned. Print flushed KiB, not MiB. Split the fence counter by timeout == 0 vs > 0, per client. | diagnosis of the 0.8 ms/submit | none | **Batch B1** |
| P4 | **Activity-gated floor + touch boost** (sheng model; official per memory "official way first"): keep L11/L8 floors only while there was a touch (native_hid_input_events / wuji_touch_frames) or GPU submits (pandora_gpu_issued in 2 of the last 4 windows) within 300 ms. Otherwise floor 0 (plain schedutil). Touch boost: d0 ≥ L17 (2.36 GHz), d1 ≥ L14 for 600 ms after the last touch report. Not pudding's "top": that is what heats the 6-core domain, and sheng's full-top boost targets a 1-3-core P cluster. Counters: boosts and floors started. Off switch via a wuji-f bit (to assign). | B: idle d0 from ~1.6 GHz requested to <0.8 GHz, est. 0.1-0.3 W. S: faster first frame on cpus 6-7 (768 MHz -> L14 on touch) | low (no hang path; worst case is jank the user will see) | **Batch B1** |
| P5 | **Thermal step-down at 95 C** (pudding uses 85/95/100), 5 C hysteresis. Use the DT's 112 C for the pause step instead of 118 C. Keep 114 C unplug. | B/heat: boot storm stays out of LMh clipping and `taken` churn. Slightly slower storm. | low | **Batch B1** |
| P6 | **Core retention hook**: port data-a-live 0215's cpu.c hunk (cpu_idle -> pandora_idle_wfi(cpu, rtcPop)), gated by a wuji-f bit, keeping the 8-refusal fallback. Watch the interaction with armcpu-idle-latency-us=50 (idle pop 50 us early). | B: est. 0.15-0.4 W idle (largest unmeasured CPU item) | **medium**: PSCI CPU_SUSPEND under Gunyah has not run on wuji; a hang would kill the whole batch | **B2** (perf boot), bit off in B1 |
| P7 | **Wi-Fi poll back-off** while no MSI, no link, no scan and nothing queued: 1 ms -> 10-20 ms, back to 1 ms on activity. The real fix is MSI delivery, then ASPM L1. | B: ~5 % of a core, 840 wakeups/s on cpu1 | low, but it touches the Wi-Fi path under test | **Not B1** (it would confound the Settings Wi-Fi test). Hand to the Wi-Fi owner for B2. |
| P8 | **GPU DDR vote A/B**: `pandora_gpu_bw`-equivalent through a wuji-f bit, index 3 (DT bus-freq) vs 1. Measure with P2/P3. | S: unproven. B: costs idle DDR power while the vote is fixed | low-medium (GMU HFI vote at 36 s; failure = black UI) | B2 |
| P9 | **Fewer BOs in the flush walk** (only if P3 shows flush dominates). Short term: per-BO flag "CPU has a writable mapping" or a "scanned clean since last map" flag, so GPU-only render targets are skipped. Official: SubmitManifest (UniXNU NativeAdrenoSubmit.cpp acquireImportedScoped). | S/B: up to ~19 % of a core while animating | medium (stale-cache rendering bugs; visible, not a hang) | B2/B3 |
| P10 | **Shared fence status page** (UniXNU NativeAdrenoPublish.cpp gStatusPage; advertise NativeAdrenoParamsStatusPage; 'STAT' memory type). Removes ~960 traps/s and their gpu_lock contention. | S/B | medium | B3 |
| P11 | **GPU busy % without DCVS**: read-only XO0 busy counter, logged every 10 s at the fixed vote. Do not restart gpu_dcvs_thread. | diagnosis for any GPU level decision | low-medium (GMU counter-enable register writes) | B2 |
| P12 | Multi-core energy ceiling (d0 ≤ L21 when ≥ 3 of cpus 0-5 are ≥ 80 % busy and no touch boost) | B/heat | low | after P1 data |
| P13 | Touch idle-scan mode (controller-side) rather than a longer host sleep. Keep 8 ms (pudding) host sleep. | B small | low | later |
| P14 | GPU HWCG (KGSL gen8 A840 table), IFPC/slumber, screen-off 160 MHz vote, DCVS re-enable after the client-exit reset is understood (compare HFI dependency votes for levels 9 vs 10). CPUCP memlat. Skin-temperature input to pandora_cpu_body_cap. perfctl (data-a-live 0205) for top threads. | B large (GPU idle floor), S | high / large | later, one feature per boot |

### Next test boot (B1) = Settings Wi-Fi/BT fix + audio-service fix + P1-P5
- All five are telemetry or governor-policy changes in wuji_cpu.c (xnu patches 0011/0015), WujiBattery.cpp and WujiGpu.c/WujiAdrenoUserClient.cpp logging. None touches Wi-Fi, BT, audio or the GPU vote and corner.
- Attribution: the live USB console (wuji-f 0x1) carries the new 60 s governor rows, the 30 s power rows and the split SUBMIT rows.
- Run ≥ 600 s with a quiet idle stretch of ≥ 3 min (screen on, no touch) plus a UI stretch. That yields idle W, UI W, time at each level, taken/LMh counts and the submit breakdown.
- If P4 causes visible jank, the counters show whether the boost or floor fired. Turn it off via its wuji-f bit in B2.

### B2 (perf boot, after B1 numbers)
P6 retention (bit on), P8 DDR A/B, P11 GPU busy, P7 if the Wi-Fi owner agrees, and P9 if P3 shows flush > 50 % of submit time.
For a clean power number, unplug USB for 10-20 min and read BootLog from UFS (uAh delta), or keep USB and use `usb + battery` terms (±0.25 W resolution).

---

## 3. Key evidence lines (for re-checking)
- live127 l.766-775 (SCMI checks, factors), 778-784 (start at 27/26, temps), 1361-1774 (THERMAL 105.1-105.5 C, caps 26->22), 2345-2348 and 3951-3954 (60 s rows), 187/767/772 (battery and USB), 3943-3944 (Wi-Fi worker), 1214 (touch 175 frames / 2 s), 3791-3886 (SUBMIT 780-814 us at 240/s, 2 IBs).
- `grep -rhoE "firmware [0-9]+ \(taken\)" captures/` -> fw < request under load (apfs-27, 42, 56, 63, 69-82, 106).
- apfs-100-touch-1 console-wuji 39.860 s: usbuA=1341000 at usbuV=4661000.
- WujiGpu.c 1711-1741 (gpu_level8 vote), 3584-3597 (flush_all forced), 3758-3815 (ring wait + flush walk), 3850-3863 (SUBMIT stats), 4518 (gpu_opp_bw), 4828 (DCVS gated), 4085 (HWCG off).
- WujiAdrenoUserClient.cpp 641-655 (fence counter). WujiWifiProbe.cpp 754-777. TouchProbe.cpp ~755 (idle 8 ms = pudding).
- Built cpu.c (UniXNU/out/wuji/ipados-27.0.1-24A446/wuji_ipados27/tree/.cache/xnu-work/osfmk/arm64/cpu.c ~608-634): plain WFI.
- refs/data-a-live/xnu/patches/0215-pandora-idle-dpu-probe.patch l.462-483 (the missing cpu.c hunk).
- refs/UniXNU-sheng/package/CpuFreqProbe.cpp l.15-40, 1110-1135 (touch boost 1000 ms, frame floor 60 %/300 ms, throttle/ramp counters).
- refs/UniXNU-pudding/scripts/pudding_cpu.c l.104-108, 530-553 (600 ms input boost to top).
