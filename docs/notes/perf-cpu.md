# wuji CPU frequency / thermal / power audit (read-only)

Worktree: ~/code/unixnu/wuji-align. Code: patches/xnu-12377/0011-wuji-sm8850-cpufreq.patch (bsd/dev/wuji_cpu.c +
osfmk/arm/wuji_cpu_idle.c, a verbatim port of data-a-live pandora_cpu.c 0200-0205/0213), 0014 (started-CPU check), 0015 (log
interval), 0056 (weak GPU-cap symbols). Evidence: captures/apfs-127-stale-1/console-wuji.txt, scratchpad/usb-live127.txt (hands-on),
the governor/thermal lines of apfs-92..127, wuji DT (captures/wuji-gpu/wuji.dts). Nothing was written to the device.

## TL;DR (中文)

- CPU 调频本身是通的：两个域都走 SCMI fast channel，固件跟得上（level 写多少就是多少，时钟测量与档位线性一致）。"1.36x" 只是测量循环的
  读数系数（d0 1.36、d1 1.14），不是频率错。"domain 1 limit 2" 是 PERF_LIMITS_GET 在 fast-channel 模式下的无意义读数，并不生效
  （同样 limit 2 时 d1 跑到过 level 23-26）。
- 105 C 是真的结温（同一组 tsens，与 Android DT 的 thermal-hal 105 C 一致，99 s 那行 40 C 只是负载结束 11 s 后的快照），每次开机
  63-95 s 都会撞到 105 C（apfs-100..127 全部 18-48 次 thermal 事件，d0 首分钟平均 3.3-3.45 GHz）。
- 功耗主要问题：(1) d0 静态下限 level 11 (1.67 GHz) 几乎从不释放——空闲 8 % busy 时 d0 平均仍 1575-1620 MHz（只有约 5 % 时间降下来）；
  (2) 多核满载时直接冲到 3.4-3.63 GHz（每周期能耗是 2.9 GHz 的 1.5 倍、1.67 GHz 的 2.3 倍）；(3) GPU 提交路径每次扫描全部 BO 页的
  脏位，0 MiB 刷新却每次 ~800 us，240 次/秒 ≈ 一个核 19 %；(4) 没有触控/帧感知的升频，所以才靠静态下限保流畅。
- GPU 频率：仍是固定 500 MHz + 固定 2.14 GB/s DDR 票（pandora_gpu_perf=9），DCVS 代码在但因跨 NOM 边界重启而关着。
- 功耗实测只有开机 3 条：电池 100 % + USB 供电时，输入功率 1.74 W（36 s）→ 4.98 W（39.7 s 开机风暴），之后没有采样。

## 1. What the governor does (code, wuji_cpu.c)

- Probe at uptime ~39.6 s (thread sleeps 3 s after bsdinit): SCMI perf v4.0 on pdp0 shmem 0x81f08100, 2 domains, flags 0xea000000
  (bit 25 = level-indexing mode, so "level" = index, not kHz; bit 27 = fast channel). d0 'PDP0' 28 levels 384-3628 MHz, sustained 27;
  d1 'PDP1' 31 levels 768-4742 MHz, sustained 26 (4396). The code's d1 table stops at 26, so the 4 boost levels 27-30 are never used
  (correct: they are the firmware's non-sustained boost).
- Set method check: d0 by SCMI msg 7 works, then switches to its fast channel 0x19980118/db 0x1998011c; d1 ignores msg 7 (stays at 8)
  even with the pdp1 doorbell, follows only its fast channel 0x1a980118/db 0x1a98011c. Both end on method 2. Good, matches pudding.
- Loop: IOSleep(16) windows. busy(d) = busiest CPU of the domain (recount idle time). need = 1.25 x busy x cur kHz; if busy >= 90 %
  need >= 2 x cur (hispeed). Up immediately, down after 4 windows (max of wanted). Floor: d0 level 11 (1670 MHz), d1 level 8
  (1747 MHz), dropped to 0 only after 12 windows in a row with the busiest CPU < 10 %. Cap: sustained level, thermal cap, body cap.
- Thermal every 6 windows (~100 ms): per core max of its two tsens sensors; >= 105.0 C -> domain cap = one level under min(cap, level)
  every 100 ms; < 100 C -> cap +1 per 100 ms then off; >= 114 C hot-unplug core (not cpu0), back < 108; >= 118 C cap 0. GPU >= 95 C
  -> GPU level cap (pandora_gpu_thermal_top, only consumed by WujiGpu DCVS).
- Logging: every pandora_cpu_log s (default 60), but gated by `round < 4000 || round % 1250 < 125`.

Ramp latency (from code, window ~16.5 ms): floor 1670 -> 3398 MHz (L25) in 1 window when a core is >= 90 % busy, -> L27 in the next;
from the quiet state (L0) one window to the floor (quiet resets, floor re-applies) then L25. So worst case ~33-50 ms to full clock;
down takes 4 windows (~66 ms); quiet drop needs ~200 ms of all-6-cores < 10 %.

## 2. Measurements from the logs

### 2.1 Governor averages (60 s windows; "busy" = mean over windows of the busiest CPU in the domain)

| capture / time | per-CPU busy % (0-5 / 6-7) | d0 busy, avg MHz | d1 busy, avg MHz | note |
|---|---|---|---|---|
| 127 live, 40-100 s (boot) | 36-45 / 27-28 | 78 %, 3321 | 30 %, 2224 | 222 / 258 level changes |
| 127 live, 340-400 s (user touching UI) | 15 16 16 13 8 4 / 2 2 | 28 %, 1443 | 3 %, 1103 | d1 at L0 768 most of the time |
| apfs-93/98/99/92/94, 700-1720 s (idle) | 1-3 / 0 | 8 %, 1575-1620 | 0 %, 772-828 | d0 floor never released |
| apfs-114/116/117 400 s (idle) | 1-4 / 0 | 6-9 %, 1121-1241 | 0 %, 840-875 | |
| apfs-125/126 400 s | 46-51 (5 cores) / 5-8 | 56-58 %, 1761-1833 | 6-8 %, 1658-1708 | unexplained ~50 % background load |
| apfs-100..127 first 60 s | — | 78-94 %, 3284-3457 | — | every boot |

Time-at-level estimate (only averages are logged): at idle avg 1590 MHz with floor 1670 means at most ~5-6 % of the time below the
floor ((1670-1590)/(1670-384)); in the 340-400 s UI minute ~18 %. The floor is effectively a static 1.67 GHz minimum for 6 cores.

### 2.2 Thermal

- apfs-127: little cores at 105.1-105.5 C during 64.1-67.7 s and 82.8-88.4 s; d0 cap stepped 26 -> 22 (3513 -> 3033 MHz), d1 never
  capped (big peaked 103.5-104.6 C, under the 105.0 trip). Every capture apfs-100..127 shows 18-48 such lines between ~61 s and ~97 s,
  lowest cap 21-22 (2899-3033 MHz).
- Is 105 C real? Yes:
  - Same registers for both lines (cpu_temp_of / cpu_temp_max on tsens1 0xc22a000 sensors 0-11, tsens3 0xc22c000 0-3) and the
    mapping matches wuji's own DT (cpu-0-N-M -> tsens1 (phandle 0xc3) sensor 2N+M; cpu-1-N-M -> tsens3 (0xe9)).
  - The "temperature 40.7-44.6 C" line is a snapshot at 99.9 s, 11.5 s after the last thermal event (88.4 s, already 86.8/78.7 C and
    falling ~10 C per 100 ms when the cap bites); in apfs-93 the same line at 99.5 s, taken during load, read 101.2 / 101.1 C.
  - Readings plateau exactly at 105.1-105.5 C and never pass it: that is the CPUCP/LMh firmware limiter clamping at the DT's
    thermal-hal-config 105 C (data-a-live freq5 saw the same 104.8 C ceiling with no OS control). Our 105.0 C step-down is therefore
    redundant with the firmware: it only engages when the firmware is already clamping.
- DT mismatch (minor, never reached): wuji DT cpuN-emerg0-cfg is 112 C hyst 4 (cooling device cpuN-pause), cpuN-emerg0-1-cfg 114 C
  hyst 6 (cpuN-hotplug). Code uses Xiaomi's 118 C for the "pause" step (cap to level 0). reset-mon-cfg 125 C matches.
- No skin/body temperature: cpu_bcap is never set (pandora_cpu_body_cap has no caller; pandora_therm.c 0257 not ported). Android on
  this tablet throttles on skin/board NTCs (dmesg lenovo_sys_temp ap-therm, quiet-therm...; logcat thermal_changed skin 29.3 C).

### 2.3 "domain 1 limit 2" and "domain 0 limit 255"

PERF_LIMITS_GET (msg 6) returns max 27 / 30 at probe, then 255 for d0 and 2 for d1 for the rest of every boot once the fast channels
are in use (also noted in data-a-live 0204). It is not an enforced cap: apfs-93 shows d1 at level 26 (firmware 24) and apfs-21 at
level 23 while "limit 2" was reported; apfs-101 d1 at 15. The governor no longer uses it (0204 removed the cap). Treat it as an
unexplained readback of pdp0's view of the limits; not a cause of anything. If the real LMh clamp is wanted, read the SCMI
notifications (PERF_NOTIFY_LIMITS msg 0xa, rx area 0x81f08000) or the CPUCP log buffers (DT pdp0_log 0x81f4a000, pdp1_log
0x81f8a000, cpucp_log 0x81210000), read-only.

### 2.4 The "1.36 x the clock"

The add-chain measure is exactly linear in the requested level on each domain, with a per-domain factor:
- d0: L27 3628 -> 4945 (1.363), L0 384 -> 522 (1.359), L5 998 -> 1360 (1.362), L11 1670 -> 2275 (1.362).
- d1: L8 1747 -> 1991 (1.140), L14 2668 -> 3041 (1.140).
The timebase is right (console.txt: `[timebase] frequency=19200000`, and the kernel's 601 s autoreset matches host wall time), so this is
how many dependent adds per cycle each core type retires in that loop (or a constant clock offset on d1), not a frequency error: the
firmware does run the level asked. The log text "about 1.36 x" is wrong for domain 1 (1.14). If the absolute clock matters (e.g. to
detect LMh clipping like sheng's throttle counter), use the AMU core-cycle counter (AMEVCNTR0<0>_EL0 vs CNTVCT) or PMCCNTR if the
hypervisor allows it, not the add chain.

### 2.5 Power (only data available)

Battery is full (status=4 FULL, capacity 10000, uA -34..-90 mA), so USB input ~= system power:
- 36.4 s: 5.054 V x 0.344 A = 1.74 W.
- 39.7 s: 4.782 V x 1.041 A = 4.98 W (launch storm, governor about to start at L27/L26; icl 1.5 A, so ~7.5 W is the input ceiling
  and anything above comes from the battery).
- WujiBattery logs only its first cycles (kLoggedCycles), so there is no later sample: no idle or UI number exists yet.

Firmware energy model (SCMI level "power", perf attributes 0x20002 bit 17 = microwatts, per core): uW/MHz is
d0: L0 26.2, L11 37.5, L18 50.7, L21 58.4, L22 64.6, L27 87.6; d1: L0 41.8, L8 58.4, L14 76.9, L26 146.4.
So per unit of work, L27 costs 2.3 x L11 and 1.5 x L21; d1 L26 costs 2.5 x d1 L8. Six d0 cores busy at L27 ~ 1.9 W of core dynamic
power by this table vs ~1.0 W at L21.

### 2.6 CPU cost seen from the GPU side (cross-check for the GPU audit)

`[PUGPU] SUBMIT` avg went 96-112 us (89-92 s, 2 IBs, CPU at ~3.3 GHz) -> 780-814 us (344-369 s, still 2 IBs, 240 submissions/s
steady) -> 535-934 us later, always "flushed 0 MiB each (flushall 1)". gpu_flush_all() is forced on (gpu_coherent && !gpu_hw_coherent)
and, for every submission, walks every page of every BO the client ever imported calling pmap_is_modified() (WujiGpu.c ~3772-3815).
Nothing is dirty, so all of it is wasted; the cost grows with the number of imported surfaces. 240/s x 0.8 ms = ~19 % of one core,
which alone keeps a d0 core over the 10 % quiet threshold (so the floor never drops) and burns power continuously while anything
animates. GPU clock: `HFI GX vote 500 MHz, 2136718 KBps` is the fixed pandora_gpu_perf=9 vote for the whole boot; DCVS (gpu_dcvs_thread)
exists but is off because switching across the NOM boundary reset the tablet (apfs-71..84). `[PUGPU] interrupt on` at 37.9 s, so fence
waits sleep; the 99k "short fence polls timed out" are short-timeout WaitFence calls (<= 2 ms) returning timeout, ~165/s syscalls, not
a CPU spin.

## 3. Comparison with the official implementations

| | wuji (now) | pudding (refs/UniXNU-pudding/scripts/pudding_cpu.c) | sheng (refs/UniXNU-sheng/package/CpuFreqProbe.cpp, SM8550 EPSS) | Apple |
|---|---|---|---|---|
| core governor | schedutil 1.25x, hispeed 2x at 90 %, 4-window down | same | 1.5x margin under 75 % busy, else top; down hold 64 ms (160 ms prime while framing) | CLPC, per-cluster, thread-group/work-interval driven |
| floor | static L11 / L8 unless 12 quiet windows | same + 600 ms touch boost to top | E: 768 MHz floor; P: >= 1/2 max unless 192 ms quiet | n/a |
| touch boost | none | to top for 600 ms (hot) | P domains to top non-turbo 1000 ms after last report (native_hid_input_events[6] + buttons) | CLPC + UI QoS |
| frame floor | none | none | GPU submits in 2 of 4 windows -> 60 % of max for 300 ms (E included), prime 100 % | work-interval deadlines |
| thermal | 105/114/118 C junction, step 1 level / 100 ms | 85/95/100 C ("handheld comfort") | pressure levels, LMh clip detection (domain state < 92 % of vote), gold shed, skin/mem thermal | skin + die, thermalmonitord |
| memory | none | none | DDR/LLCC BCM tiers by load (memBcm) | — |
| telemetry | 60 s line, gated (see bug 4.1), no per-level time, no power | 30 s line x16 | kern.unixnu_cpufreq sysctl snapshot, 16 ms ring kernel.cpufreq.bin, ramp/throttle counters | — |

wuji already includes sheng's CpuFreqSnapshot.h and BootDiagExport's kern.unixnu_cpufreq / cpufreq ring readers, but nothing provides
sheng_cpufreq_snapshot_text / native_cpufreq_ring, so they return ENOTSUP / nothing.

Apple side: no CLPC. The scheduler sees `8 CPUs in 1 clusters`, every CPU cluster type 0, so XNU runs SMP: no E/P awareness, no work
interval feedback, no recommended-core management except our thermal unplug. data-a-live's 0203 pandora_bigfirst and 0205 perfctl
callouts (busiest threads, late frames) were not ported (pandora_perfctl_* are stubs), and pandora_idle_log is never called.
The DT's CPUCP memlat (qcom,memlat ddr/llcc groups, `qcom,cpucp-enabled`) is configured by Linux over SCMI vendor protocol; on wuji
nobody starts it, so DDR/LLCC do not follow CPU load (the GPU's fixed 2.1 GB/s DDR vote is the only bandwidth floor).

## 4. Problems found

1. Log gating bug (0015 + 0011): `round < 4000 || (round % 1250) < 125` was written for 2 s ticks. With 60 s ticks only the first tick
   (~100 s) and then ~1 in 10 ticks print; stats are reset at every tick anyway. Evidence: live127 prints at 99.9 s then 399.9 s
   (skips 160/220/280/340 s); apfs-99 at 99, 1059, 1419 s. So most of a session has no CPU data.
2. Static floor never releases (power): idle d0 avg 1575-1620 MHz at 8 % busy. "Quiet" requires all 6 cores < 10 % for 12
   consecutive windows; any 1.6 ms burst in 16 ms on any core (120 Hz display/touch/GPU work, the 19 % submit scan) resets it.
3. Multi-core boost to the top (power + heat): with one core >= 90 % busy the whole 6-core domain goes to L25-L27; every boot spends
   ~30 s at the 105 C firmware clamp. L27 costs 1.5 x the energy per cycle of L21 for 25 % more clock.
4. No input/frame awareness (smoothness): the floor is the only latency protection. d1 sits at L0 768 MHz (UI minute: 3 % busy,
   avg 1103 MHz); a UI/render thread the SMP scheduler lands on cpu 6/7 runs at 768 MHz (less than half the little cores' floor) until
   the next window ramps it (16-33 ms = 1-4 frames at 120 Hz).
5. GPU submit dirty-page scan: ~0.8 ms CPU per submission with 0 bytes flushed (2.6).
6. Thermal policy is junction-only and duplicates the firmware: 105 C trip = LMh clamp; no skin limit; pause threshold 118 C vs DT 112 C.
7. No power telemetry after 40 s (WujiBattery kLoggedCycles), so "功耗如何" cannot be answered beyond 1.7-5.0 W at boot.
8. Unattributed background load in apfs-125/126 (5 cores at 46-51 % for a minute at 400 s): perfctl top-thread logging is stubbed, so
   it cannot be named from the kernel log.
9. Misleading text: "1.36 x" for d1 (1.14); "limit" printed though meaningless.

## 5. Concrete fixes (in order of value / risk)

A. Telemetry first (no behaviour change, one boot):
   - wuji_cpu.c: drop the round gate when log_s >= 10 (print every tick), or gate by tick count.
   - Add per-domain histogram of windows per level band (e.g. <=L5, L6-11, L12-18, L19-22, L23+) and count of windows where busy >= 90 %
     while not at the cap (ramp misses), printed with the 60 s line.
   - Print usbuV x usbuA (and battery uA) every governor tick: with the battery full this is a system power meter. Export a getter
     from WujiBattery (or raise kLoggedCycles to a periodic line every 60 s).
   - Call pandora_idle_log() at the 60 s tick (retention vs WFI residency).
   - Provide sheng_cpufreq_snapshot_text (or a wuji equivalent) so kern.unixnu_cpufreq stops returning ENOTSUP.

B. Replace the static floor with event floors (sheng's model, using hooks wuji already has):
   - touch boost: native_hid_input_events[6] (HidInputProbe.cpp) changes -> d0 floor L15-L17 (2.1-2.36 GHz), d1 floor L11 (2.1 GHz)
     for 300-600 ms after the last report (not pudding's "top": that is what heats the tablet).
   - frame floor: pandora_gpu_issued() moved in 2 of the last 4 windows -> d0 floor L11 (1670), d1 floor L8 for 300 ms.
   - otherwise floor 0 (plain schedutil). Boot-args pandora_cpu_floor0/1 and pandora_cpu_boost_ms to A/B without rebuilding.
   Expected: idle d0 from ~1590 MHz average to the 400-800 MHz range; UI start latency better than today on cpus 6-7.

C. Energy-aware ceiling for multi-core load: when >= 3 of cpus 0-5 are >= 80 % busy and no touch boost is active, cap d0 at L21
   (2899 MHz); allow L22-27 only for single-thread bursts or during a touch boost. Same idea for d1: cap at L14-L16 unless boosted.
   This keeps launch storms off the 105 C clamp (boot today: ~30 s at 105 C, 1.9 W -> ~1.0 W core dynamic by the firmware's table).

D. Thermal: step-down at 95 C (hyst 5) as an OS trip under the firmware's 105 C, keep 114 C unplug, use the DT's 112 C for the
   pause step. Later add a skin input (PMIC ADC ap-therm/quiet-therm, what lenovo_sys_temp reads) and feed pandora_cpu_body_cap.

E. GPU submit scan (WujiGpu.c gpu flush loop): only scan BOs referenced by this submission's IBs/resources, or keep a per-BO
   "CPU-mapped writable" flag and skip GPU-only surfaces, or skip BOs whose pages were found clean since their last CPU mapping.
   Saves ~19 % of a core during animation and lets the quiet logic work.

F. Lower priority:
   - Governor tick: stretch to 50-100 ms when both domains are at floor 0 and quiet; wake on touch / GPU submit.
   - Port data-a-live 0205 perfctl callouts (top threads, late frames) to name background CPU hogs (apfs-125/126).
   - Consider pandora_bigfirst-style placement or a d1 floor during frames so UI threads on cpus 6-7 do not start at 768 MHz.
   - Start CPUCP memlat over SCMI vendor protocol (Linux qcom dcvs memlat) for DDR/LLCC scaling; larger project.
   - Fix the "1.36 x" text per domain; stop printing "limit" or label it "pdp0 readback".

## 6. Files

- ~/code/unixnu/wuji-align/patches/xnu-12377/0011-wuji-sm8850-cpufreq.patch (governor, thermal, idle)
- ~/code/unixnu/wuji-align/patches/xnu-12377/0015-wuji-cpu-log-interval.patch (log interval; gating bug interacts here)
- ~/code/unixnu/wuji-align/package/WujiGpu.c (submit flush scan ~3772-3815, DCVS ~4490-4670, pandora_gpu_issued 3053)
- ~/code/unixnu/wuji-align/package/HidInputProbe.cpp (native_hid_input_events for a touch boost)
- ~/code/unixnu/wuji-align/package/WujiBattery.cpp (logCycle / kLoggedCycles, power samples)
- ~/code/unixnu/refs/UniXNU-sheng/package/CpuFreqProbe.cpp (touch boost, frame floor, throttle/ramp counters, memBcm)
- ~/code/unixnu/refs/UniXNU-pudding/scripts/pudding_cpu.c (85/95/100 C, 600 ms input boost)
- <scratchpad>/perf-cpu-power.txt (the three power samples)
