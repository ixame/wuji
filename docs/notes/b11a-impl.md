# b11a implementation: P6 core retention (step 1), thermal level for iPadOS, low-battery guard

Worktree ~/code/unixnu/wuji-align (align/official at 02b6013), uncommitted. No boot, no flash, no commit.
Plan followed: scratchpad/b11-check.md steps 0, 1 and 2, including its drop list and hazards.
Boot argument in board.toml: **wuji-f=0x5e200af** (boot A). Control B from the same kernel: **0x5a200af** (payload only).
Command line 991/1000 in both (same length as b10's 0x52200af). No new arguments.

## Step 0: housekeeping

| item | done |
|---|---|
| b10-impl.md l.68-69 fallbacks | corrected in place: 0x40000000 -> **0x452200af**, 0x80000000 -> **0x852200af** (the old 0xd2200af / 0x152200af set 0x8000000 / 0x10000000) |
| bit map (porting.toml configuration findings, the feature-gate entry at l.47) | 0x400000 WUJI_F_CPU_RETENTION (0074), 0x800000 WUJI_F_THERMAL_LEVEL, 0x20000000 reserved AppSync, 0x10000000 reserved mic, 0x8000000 free (guard needs no bit), 0x10 kept back; the realign-gpu DCVS set must move if revived; the word is nearly full |
| patch numbers | 0074 P6 core retention, **0075/0076 reserved** for sheng's AppSync runtime / user trust (B11b), **0077** the thermal look's cache (new, see below). Recorded in porting.toml |

## Files changed

| file | change |
|---|---|
| patches/xnu-12377/0074-wuji-cpu-core-retention.patch (new) + series | the design's patch with: a header; PIDLE_NO_POP commented as a no-op guard (only rtclock_init / cpu_data_init store EndOfAllTime; every setPop is capped at DECREMENTER_MAX); all new/changed formats in __DATA_CONST (PIDLE_FMT, as wuji_cpu.c's CPU_LOG). Logic unchanged: wuji-f 0x400000, PIDLE_MASK 0x3e (cpus 1-5, never cpu0), DT "ret" CPU_SUSPEND(0x4) when pop - now >= 560/686 us, counters per CPU on 128-byte lines, late-wake stop (3 retention wakes > 50 ms late) and 8-refusal stop, PSCI bit labels fixed, stall text `ret=%u` |
| patches/xnu-12377/0077-wuji-cpu-thermal-cache.patch (new) + series | bsd/dev/wuji_cpu.c: `volatile int32_t wuji_cpu_thermal_now[4]` = hottest core cpus 0-5, cpus 6-7, GPU (tenths, INT32_MIN none), look count (release store), written at the end of each cpu_thermal look (~100 ms). Nothing else |
| package/WujiThermalLevel.h (new) | sheng ThermalLevel.h adapted: wire format, sheng's trip/hysteresis rule and stale rule, client counts, row; wuji inputs (cpu0-5, cpu6-7, gpu from the cache; sheng's battery and charger inputs), trips CPU 95/105/112 (5/5/4), GPU 95/105 (5/5, no trapping), battery 42/45/48 (1.5), charger 8/12/15 (2); iOS units 0/20/30/40 with **WUJI_THERMAL_IOS_CAP 30**; never 50; WUJI_F_THERMAL_LEVEL 0x800000; all formats/tables in __DATA_CONST |
| package/WujiThermalLevel.cpp (new) | sheng ThermalLevel.cpp: AppleSMCSensorDispatcher + UserClient (Apple names), selectors 0-3, entitlement check verbatim, late class registration (preModLoad / static init / postModLoad). Removed: ThermalProbe, IOPM root-domain notification and "sleeping" admission (macOS-only). Reads only the 0077 cache (no tsens MMIO). Publishes at the late probe even before the first thermal look (the probe runs at ~36 s, the governor's first look at ~39.6 s, thermalmonitord at ~61 s on apfs-132); until the look count moves the SoC inputs count as none. Logs: published, opens (first 4), refusals (first 4), each level change (first 100). Exports sheng_thermal_level_row for BootLog (shown only with log-power=1, which wuji does not set) |
| package/tests/wuji_thermallevel_host.c (new) | host test (sheng practice): trips, hysteresis, iOS units and cap, stale rule, battery/charger, answers, row. `cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined` passes |
| package/LegacyDisplayProbe.cpp | `wuji_thermal_level_publish()` after wuji_bt_early (before launchd) |
| scripts/build-wuji-legacy-display-27.py | compile WujiThermalLevel.cpp, take `__DATA,__mod_init_func` out, globalize `__GLOBAL__sub_I_WujiThermalLevel.cpp`, data_const_strings, link (as ShengAudioService); sources list |
| package/WujiBattery.cpp | low-battery guard (below) |
| board.toml | wuji-f 0x52200af -> 0x5e200af; comment with control B and fallbacks |
| porting.toml | bit map / patch numbers (configuration), cpu area (0074/0077 paths, configuration, findings, limits, next action), power area (paths, configuration, thermal and guard findings, limits) |

### Low-battery guard (WujiBattery.cpp, b11-check §4 form)

- Evaluated at each finished refresh cycle (publish). Cycles closer than 8 s to the last counted one (a notification burst) are one refresh.
- critical = external_known && !external, discharging (snapshot current < 0), uptime >= 120 s, and (percent <= 3 on 2 consecutive refreshes
  or voltage <= 3450 mV on 3). Unknown USB state counts as plugged (never triggers on a missing reading).
- Refresh every 10 s instead of 30 s while on battery and <= 10 % or < 3600 mV.
- critical before 120 s uptime: one "would reset (dry, uptime < 120 s)" line.
- critical: a kernel thread runs the 60 s grace (1 s steps); a refresh that sees external power during the grace cancels it. Then
  `sync(NULL, NULL, NULL)` on its own thread, waited for at most 10 s, then **0035's reset request**: `wuji_autoreset_note_reboot()` (the
  existing exported flag setter; the autoreset thread flushes the log and does SYSTEM_RESET2 warm 5 s later, its line reads "user space
  asked for a reboot"; the guard's own line comes first). No kernel change, no new export. If wuji-autoreset is off: a "no reset" line.
- No wuji-f bit, no PE_halt_restart handler, no reboot_kernel, no unmount. AtCriticalLevel untouched (sheng's <= 2 %).
- All guard state lives outside the class (kalloc_type signature), its literals in __DATA_CONST.

## Host checks

- Compile (cc1.py = build-wuji-legacy-display-27.py's compile_cpp flags, -Werror; cc.py = the kernel's own .o.json recipes):
  - wuji_cpu_idle.c, cpu.c (osfmk recipes), wuji_cpu.c (bsd recipe): rc 0, warnings identical old/new (4, 4, 7 toolchain warnings).
  - WujiBattery.cpp, LegacyDisplayProbe.cpp: rc 0, warnings identical old/new. WujiThermalLevel.cpp: rc 0, 0 warnings.
  - Late object steps run by hand: `__mod_init_func` removed, `__GLOBAL__sub_I_WujiThermalLevel.cpp` external; after data_const_strings
    no __TEXT,__cstring/__const left (__TEXT only __text).
- Section growth:
  - wuji_cpu_idle.o: __text 2284 -> 2928, **__cstring 652 -> 236** (-416), __DATA_CONST +566, __bss 512 -> 1608. cpu.o __text +8.
  - wuji_cpu.o: __text +76, __data +16, __cstring unchanged.
  - WujiBattery.o: __text +1500, __cstring unchanged (552), __DATA_CONST +902, __bss +44.
  - WujiThermalLevel.late.o (new): __text 7744; everything else __DATA / __DATA_CONST (the stack key table that became a 16-byte
    __TEXT,__literal16 constant is now a __DATA_CONST table).
  - LegacyDisplayProbe.o: __text +4.
  - Net: __TEXT strings/constants -416 B; __text about +9.97 KB. Check the linked kernel's __TEXT_EXEC / __DATA_CONST report
    (fix-wuji-prelink.py) at build time.
- git apply: fresh `git clone --shared` of out-aes/feeds/xnu-3199e8bc at ac9718f, the last build's xnu-patches.list (149) + 0074 + 0077 =
  **151/151 applied** with plain `git apply` (UniXNU scripts/unixnu/patches.py does the same). The device part of the list matches
  pre-os-series + series order. Resulting wuji_cpu_idle.c, cpu.c and wuji_cpu.c are byte-identical to the files compiled above;
  0077 reverse-checks.
- board.toml / porting.toml parse (python3.12 tomllib); kernel_args 991 bytes, wuji-f=0x5e200af.
- Thermal host test passes (ASan/UBSan).

## Expected log lines

### P6 (boot A, wuji-f 0x5e200af)
1. ~39 s: `PANDORA IDLE: PSCI 1.1; CPU_SUSPEND features 0x3 (OS-initiated mode yes, extended state ids yes); SET_SUSPEND_MODE 0, STAT_RESIDENCY -1`
2. `PANDORA IDLE: core retention on (wuji-f 0x400000; DT "ret" 0x4 on cpus mask 0x3e when the next timer is at least 560 us / 686 us away)`
3. Each governor line (every 60 s):
   `PANDORA IDLE: ret x average / wfi: 0: 0 x 0 us / W 1: R x A us / W ... 5: R x A us / W 6: 0 x 0 us / W 7: 0 x 0 us / W | mode 1, refused 0 (last 0)`
   `PANDORA IDLE: near short late-ret late-wfi max-late-us: 0: 0 0 0 L 0 1: n s l L m ... 7: 0 0 0 L 0 | late stops 0`
   (WFI counts W are no longer 0: the counter now sits in the function that runs.)
4. Any `wuji-stall: cpus` report ends each CPU with `ret=0` (or `ret=1` for a CPU inside CPU_SUSPEND).

### P6 (control B, 0x5a200af)
- `PANDORA IDLE: WFI only (wuji-f 0x400000; ...)`; ret 0 everywhere, near 0 everywhere, W > 0 on all 8 CPUs, late-wfi as baseline.

### Thermal level (A and B)
1. ~36 s: `wuji thermal: level service published (cpu0-5, cpu6-7, gpu from wuji_cpu's looks; battery; charger shown only), mTPL only, iOS units, cap 30; now 0 (nominal), thermal looks so far 0`
   (looks may be 0: the probe runs before the governor's first look; that is expected.)
2. ~61 s: `wuji thermal: open 1 by pid <thermalmonitord>` (no `refused` line).
3. First read in the storm (apfs-132: little 97.7 C at 62.7 s): `wuji thermal: level 1 (moderate), mTPL 20; cpu0-5 97.x cpu6-7 9x.x gpu 5x.x batt 2x.x chg 0; reads 1 opens 1 refused 0`
   maybe `level 2 (heavy), mTPL 30` if a core touches 105 C; after the storm, below 90 C: `level 0 (nominal), mTPL 0; ...`.
4. Unified log (if captured by log-sys): thermalmonitord without `AppleSMCSensorDispatcher not enabled on this device` /
   `Could not open connection with AppleSMCSensorDispatcher`; `<Notice> mTPL = 20` then `= 0`.

### Low-battery guard (A and B, plugged on the USB console)
1. ~36 s (first battery cycle): `wuji battery guard: on (critical = no external power, discharging, uptime >= 120 s, <= 3 % below 3800 mV on 2 refreshes or <= 3450 mV on 3; grace 60 s, then sync <= 10000 ms and wuji-autoreset; AtCriticalLevel stays <= 2 %)`
2. Same cycle and then every 300 s: `wuji battery guard: 100% 4496 mV 53 mA ext 1 -> idle (hits 0/0)` (current positive = cell charging).
3. Never on a plugged boot: `critical`, `would reset`, `fast`, `grace over`, `sync`, `resetting through wuji-autoreset`.

## Pass / fail: boot A vs control B

| check | A (0x5e200af) pass | B (0x5a200af) pass | fail -> next boot |
|---|---|---|---|
| boot | Home Screen, 600 s, `wuji-autoreset: timeout at 600 s` | same | hang / Gunyah watchdog reset / panic in A only -> clear 0x400000 (0x5a200af) |
| retention works | mode 1, refused 0, R > 0 on cpus 1-5 in quiet minutes, A in the ms range (data-a-live: 10-20 ms little cores) | ret 0, mode 0 | refused > 0 or mode 0 -> clear 0x400000; report `last` error |
| cpus 0, 6, 7 | ret 0 (mask) | ret 0 | ret > 0 there = mask bug |
| wake safety | late stops 0; late-ret per CPU of the order of late-wfi (B and A's cpu0); max-late-us < ~1-2 ms typical, never > 50000 | late-wfi baseline | late stops > 0, or a `wuji-stall` with ret=1 -> Gunyah wake problem: keep WFI, clear 0x400000 |
| UI | touch, scrolling and the lock sound at 260 s feel as B | reference | visible lag in A only -> clear 0x400000 |
| thermal service | published, open 1 by thermalmonitord, refused 0, mTPL 20 in the storm, 0 after; at most a few changes (no flapping inside 5 s); never mTPL > 30 | same | refused / not opened / brightness drop / app kills -> clear 0x800000 (A: 0x56200af, B: 0x52200af) |
| guard | `on` line and `idle (hits 0/0)` rows only | same | any critical on a plugged boot = bug (remove in code, no bit) |
| b10 features | speakers lock sound, Wi-Fi scans, BT, GPU rows as apfs-132 | same | regression in both = thermal or guard (bisect by 0x800000) |

Both fail -> 0x52200af (b10).

## Power: how to judge without unplugged windows

The USB-console cycle keeps the cable in, so the battery is charging/full and `dQ` is ~0; the check's unplugged >= 5 min dQ windows
cannot happen in this cycle. What can be judged instead, in this order:

1. **Retention residency (direct)**: per CPU and 60 s line, ret share = R x A us / 60 s. Compare with the idle share from the governor's
   `busy per cpu` line (idle = 100 - busy). Report for cpus 1-5 in the quiet minutes (after ~240 s, untouched): ret share / idle share
   (how much of the idle time the core spent in ret instead of WFI), and near / (near + ret) (opportunities lost to a near timer).
   short / ret > ~50 % on a CPU = retention mostly wasted there (step-2 predictor input). This is the evidence that the physical cores
   could be lowered; the watts themselves are an estimate (0.05-0.15 W for five cores, unmeasured).
2. **Wake quality**: late-ret vs late-wfi rates and max-late-us per CPU (A) against late-wfi (B and A's cpu0); late stops 0.
3. **Faults and stalls**: refused 0, mode stays 1, no `wuji-stall` with ret=1, no watchdog reset, exits/crash summary as B.
4. **Side effects**: `[idle] enter` and IPI/timer counts per CPU (BootLog, 0039 stall counters if any), governor busy/frequency and
   level-band rows (should be unchanged: retention time is idle time), PANDORA THERMAL little-core temperature in the quiet minutes
   (a lower reading in A is a hint, not a verdict).
5. **Plugged `wuji power:` rows**: median `sys` mW over the same quiet stretch in A and B. Row noise is +-0.25 W and plugged rows swing
   2.2-6.6 W (apfs-132), so only a difference above ~0.3 W counts; smaller differences are "inconclusive", not "no gain".

The power verdict proper (dQ over >= 5 min unplugged at a similar battery temperature) needs a boot without the console on the cable:
for example an unplugged stretch in a later non-console boot (B11b's USB/AppSync boot after pairing, or a dedicated BootLog-only boot),
A vs B by wuji-f from one image. BootLog keeps logging without the cable.

## Hazards and drops honoured

- PIDLE_MASK never includes cpu0; P6 steps 2-4 not started. IPI blind spot (SPI IPIs) documented; `ret=1` in stall text.
- Thermal: cache only (no new MMIO reader), cap 30, never 50, mTLL not published, no IOPM / sleep path.
- Guard: no halt handler, no reboot_kernel / unmount, no wuji-f bit, AtCriticalLevel stays <= 2 %. Settings > Shut Down still ends as
  `wuji-reboot: launchd[1] opt 0x8` -> `holding` -> `wuji-autoreset: user space asked for a reboot` (no power-off criterion).
- 0x8000000 left free; AppSync / mic bits only reserved.

## Open points for the lead

- 0077 is a new kernel patch number outside the plan's list (the plan reserved 0075/0076 for AppSync and had no number for the cache).
  If AppSync is added later, append 0075/0076 after 0077 in series (they touch different files) or renumber 0077 to 0075 and AppSync to
  0076/0077 before the first AppSync commit.
- The guard's reset line from 0035 reads "user space asked for a reboot" (it reuses that flag); the guard's own lines identify the cause.
- Guard trigger path (grace, sync, reset) is host-checked only; a drain test (b11-check item 8) is the only way to see it fire.

## Independent review (b11a review pass)

Checked: 0074 against the built tree's cpu_idle / SetIdlePop / ClearIdlePop / timer_resync_deadlines (rtclock.c, arm_timer.c), the DT
(captures/wuji-gpu/wuji.dts: psci method "smc", idle-states "ret" arm,psci-suspend-param 0x4 for both clusters, no local-timer-stop),
data-a-live wsl/pandora_cpu_idle.c (same SMC64 CPU_SUSPEND, x2 = 0); 0077 against cpu_thermal's 16 ms x 6 loop; the thermal service's
selectors, entitlement, publication and gating; the guard against ShengBattmgr's snapshot (missing readings give 0 / unknown, never a hit),
0035's note_reboot and xnu's sync(); the series (0074 + 0077 reverse-apply cleanly on the b11a tree); kernel.json of the b10 build
(__TEXT_EXEC 0xba0000 used, room 0xbb0000: the ~10 KB of new __text fits).

P6 verdict: correct as built. CPU_SUSPEND is entered with DAIF masked exactly where WFI was (Linux cpuidle-psci does the same), standby
(bit 30 clear) so no context is lost, the decrementer (CNTV) keeps running, the near-timer case never suspends (cpu_proximate_timer and the
560 us check), cpu0 is outside PIDLE_MASK, refusals fall back to WFI for that entry, 8 refusals or 3 wakes > 50 ms late turn it off for
all CPUs. The PIDLE_NO_POP check is not entirely dead: a CPU whose rtclock_timer was never armed keeps rtcPop = EndOfAllTime (resync with
deadline 0 does not setPop); then ret waits for an interrupt as WFI would and the late check is skipped. Harmless; comment left as is.

Fixed in place:
1. Thermal charger input (WujiThermalLevel.h, .cpp publish line, host test, porting.toml). sheng's charger input is battmgr battery
   property 10; with wuji's qti numbering that is BATT_CHG_CTRL_LIM (Linux qcom_battmgr.c: 10 CHG_CTRL_LIM, 11 its max, 12 TEMP), the
   charge-current limit level the host's thermal service writes. iPadOS never writes it; it can only hold Android's leftover value,
   which no wuji capture has shown (BootLog's [charger] row needs log-power). With sheng's trips 8/12/15 a leftover >= 12 would publish
   Heavy (30) for the whole boot, in A and B. The value is still read and shown ("chg <n>" in the level lines), its trips are
   INT32_MAX, and readings outside 0..255 count as none. Revisit once a boot shows the value.
2. Guard percent path (WujiBattery.cpp): <= 3 % now counts only while the cell is below 3800 mV (or the voltage is unread). A cell
   really at 3 % and discharging is near 3.5 V, so a real trigger is never held back; a gauge glitch at a healthy voltage (both gauges'
   remaining reading low for two refreshes) can no longer start the grace. The voltage path (3 refreshes <= 3450 mV, >= 8 s apart) is
   unchanged. Start line now reads "<= 3 % below 3800 mV on 2 refreshes".

Re-checked after the fixes: host test passes with ASan/UBSan; WujiBattery.cpp and WujiThermalLevel.cpp compile with compile_cpp's
flags (SDKROOT iPhoneOS) with the same warnings as before (2 pre-existing in WujiBattery.cpp, 0 in WujiThermalLevel.cpp); no new
__TEXT,__cstring/__const in WujiBattery.o (552 / 52, unchanged); board.toml / porting.toml parse.

Not changed, noted:
- The guard cannot fire while charging or plugged: external counts as plugged when unknown, and discharging needs a negative snapshot
  current (raw positive = discharge, apfs-132 rows); a missing current or voltage reading reads 0 and never counts. Uptime is
  mach_absolute_time (the same clock as 0035's "at N s"), so "120 s" includes the boot loaders' few seconds.
- Stale SoC readings in the thermal service drop the SoC inputs (and their hysteresis) after 3 rounds (>= 1.5 s) without a look; the
  governor loop is a fixed 16 ms x 6, so this only happens if that thread stalls.
- Log volume: P6 2 lines / 60 s; thermal <= 4 opens, <= 4 refusals, <= 100 level changes; guard 1 row / 300 s plugged.
