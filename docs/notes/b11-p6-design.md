# b11 P6: core retention / deeper CPU idle on wuji (design, nothing in wuji-align changed)

Ready-to-apply patch (built and test-applied against the current series, see section 6):
`<scratchpad>/b11-p6-0074-wuji-cpu-core-retention.patch`
Android read-only capture script: `<scratchpad>/b11-p6-android-idle.sh`
Work files: `<scratchpad>/b11p6/` (a/ = current tree, b/ = with 0074, cc.py = build-recipe compile)

## 0. Decision

Step 1 = port data-a-live 0215's missing `cpu.c` hunk (the only XNU CPU_SUSPEND idle that has run on SM8850 hardware), with
three evidence-based changes: opt-in by **wuji-f 0x400000 (WUJI_F_CPU_RETENTION)**, **cpus 1-5 only** (cluster 0 without the
boot CPU), and **per-CPU counters + a late-timer guard** (UniXNU-aston's rule). State = DT core "ret" `CPU_SUSPEND(0x4)`, the
shallowest state the DT offers, standby type (no entry point, no context loss, no reset-vector path). No new boot-args, command
line stays 991/1000 (`0x52200af` -> `0x56200af`, same length). Cluster / APSS states are later steps (section 8).

## 1. What wuji does today (facts)

- `cpu_idle` (osfmk/arm64/cpu.c, built tree line ~632) runs plain `__builtin_arm_wfi()`. `osfmk/arm/wuji_cpu_idle.c` (0011) has
  `pandora_idle_wfi` but nothing calls it: 0011 copied data-a-live's file and dropped the `cpu.c` hunk (data-a-live
  `xnu/patches/0215-pandora-idle-dpu-probe.patch` l.462-483, `wsl/fix_0215.py`). Every 60 s log shows
  `PANDORA IDLE: ret x average / wfi: 0: 0 x 0 us / 0 ... | mode 1` (all zeros; WFIs are 0 too because the counter is only
  inside the uncalled function). The `core retention on` start line is misleading.
- wuji's own PSCI probe (logs con122/con124/apfs-120/d131): `PSCI 1.1; CPU_SUSPEND features 0x3; SET_SUSPEND_MODE 0,
  STAT_RESIDENCY -1` -> OS-initiated mode supported, extended StateID format, SET_SUSPEND_MODE present, no residency stats.
  Identical to data-a-live's phone (PLAN.md:507). Conduit SMC works (answers come back).
- Labels: 0215/0220 print bit 1 as "OS-initiated" and bit 0 as "extended". PSCI spec and Linux (`PSCI_1_0_OS_INITIATED BIT(0)`,
  `PSCI_1_0_FEATURES_CPU_SUSPEND_PF_MASK BIT(1)`) and pudding's ArmCpu.cpp:56 say the opposite. Harmless at 0x3; fixed in 0074.
- Idle load (perf-power.md): `[idle] enter` 450-750/s on cpus 0-3, 200-370/s on cpus 4-7 (before b10 P7; cpu1 had the Wi-Fi
  1 ms poll, 840 wakes/s). b10 P7 removes that poll, so idle periods on cpu1 get longer: P6 is worth more after b10.
- Boot args that matter: `armcpu-idle-latency-us=50` (XNU sets the idle timer 50 us early, SetIdlePop), `smp=1`,
  `armcpu-spi-ipi=1` (IPIs are SPIs, not SGIs), `disable-watchdogd=1`, `wuji-autoreset=600` (0042 Gunyah watchdog 30 s).

## 2. Device tree (captures/wuji-gpu/wuji.dts l.126-363, 825-895, 7683-7698)

| node | name | entry/exit/min-res us | psci param | type (bit 30) | Linux sysfs latency (entry+exit) |
|---|---|---|---|---|---|
| MEDIUM_OFF_C4 (cpu0-5) | ret | 93 / 129 / 560 | 0x4 | standby | 222 |
| LARGE_OFF_C4 (cpu6-7) | ret | 172 / 130 / 686 | 0x4 | standby | 302 |
| MEDIUM/LARGE_CLUSTER_PWR_DN (cluster-pd0/1) | ret-pll-off | 2150 / 1983 / 9144 | 0x1000054 | standby | genpd |
| APSS_OFF (cluster-pd2) | apps-pc | 2800 / 4400 / 10150 | 0x200c354 | standby | genpd |

- No `local-timer-stop` on any state; `arch_timer` has `always-on`. So the per-core timer keeps running in every state; Linux
  uses no broadcast timer here.
- Every param has bit 30 clear: from the VM's view even apps-pc is a **standby** state (CPU_SUSPEND returns like WFI, no entry
  point). Under Gunyah the hypervisor owns the physical power collapse and the vCPU context. So wuji never needs the
  reset-vector resume path (LowResetVectorBase -> resume_idle_cpu -> arm_init_idle_cpu -> cpu_idle_exit(TRUE), GIC CPU-IF and
  CNTV_CVAL restore, PoC clean of cpu_data) that aston's ArmCpu patch and sheng PR 183 build for SM8550 power-down states.
- Hierarchy (OSI form, Linux cpuidle-psci-domain): cpu-pd0..5 -> cluster-pd0, cpu-pd6..7 -> cluster-pd1, both -> cluster-pd2.
  `apps_rsc` (rpmh-rsc @18900000) and qcom,power-telemetry hang off cluster-pd2: APSS collapse needs the HLOS RSC flush
  (sleep/wake TCS + next wake-up), see section 8.
- `qcom,lpm-cluster-dev` x3 (pred-prem-cnt 2, sample-invalid-time 40 ms, cluster1 use-cluster-bias-timer): Android's vendor LPM
  governor predicts idle length; it does not just trust the next timer.

## 3. What Android does on this tablet (expected; adb not available now)

The tablet is in iOS (b10), `adb devices` is empty and no Android cpuidle dump exists in captures/ or the scratchpad. From the
DT and mainline/vendor drivers the expected picture is: driver `psci_idle`, governor qcom-lpm (vendor) or menu/teo; per CPU
`state0 WFI` (lat 1, res 1) and `state1 ret` (lat 222 / res 560 on cpu0-5, 302 / 686 on cpu6-7); cluster and APSS states as genpd
domain states with OSI (`SET_SUSPEND_MODE(1)` at boot because the DT has the power-domain hierarchy and the firmware reports OSI).
To confirm and to get Android's residency share (the target number for our `ret` share), run
`b11-p6-android-idle.sh` twice 60 s apart with the screen on and twice with it off (read-only: sysfs cpuidle
name/desc/latency/residency/usage/time/rejected/above/below, DT idle-states, lpm module params, IPI/timer interrupt counts).

## 4. Official references, judged

| source | SoC / hyp | what it does | device evidence | verdict for wuji |
|---|---|---|---|---|
| data-a-live 0215 (pandora_cpu_idle.c + cpu.c hunk) | SM8850 phone, Gunyah, same DT states, same PSCI 1.1/0x3 | replaces WFI in cpu_idle with CPU_SUSPEND(0x4) when next timer >= DT min-residency, all 8 cores, 8 refusals -> WFI | k0215 r1c: **zero refusals**, little cores 10-20 ms per entry, big cores 0.1 ms average (PLAN.md:462); default-on in all later kernels 0215-0332, HANDOFF.md "8 cores ... idle sleep" | **base**: only device-proven XNU retention on this SoC; wuji already carries its file verbatim |
| UniXNU ArmCpu (pudding SM8850) | SM8850, Gunyah | "Idle is the kernel's WFI; no PSCI CPU_SUSPEND state is entered"; armcpu-idle-latency-us=50; diag=1 idle-period histogram | pudding: 8/8 cores, idle 384/768 MHz, 49-52 C | official baseline is WFI only; keep latency=50; diag=1 needs an arg we cannot add, so 0074 counts in wuji_cpu_idle.c |
| UniXNU-aston ArmCpu 0001-psci-cpu-suspend-idle.patch | SM8550, Gunyah | processor_idle hook, power-down states 0x40000004 / cluster 0x41000044 with the reset vector, timer 2 ms early, 3 wakes > 50 ms late or a refusal -> off; boot core excluded in mode 2 | boot 9: PSCI 1.1 / 0x3, **no core made a request** (10 ms threshold, 2300-5400 idles/s) | take its **safety rules** (late-wake stop, boot-core exclusion); not its mechanism: the notify hook runs before XNU's own WFI (extra WFI after a standby return) and its power-down/resume path is not needed for wuji's standby-type states |
| sheng PR 183 sheng-psci-idle.patch | SM8550 | arm64_platform_idle_enter/resume hooks, timer migration, PoC cleaning | host checks only, no implementer in tree | not used; reference for a future power-down state |
| aston porting.toml (cpu area) | | "Gunyah traps WFI and blocks the vCPU, so a physical core and its cluster stay at the shallowest level unless the guest asks PSCI" | inference by aston | matches perf-power.md 1.5; P6's power A/B tests it |

Better-than-official points kept in 0074 (reasons): wuji-f gate (command line full; pandora_idle= cannot be added), cpus 1-5
(aston boot-core rule + data-a-live's 0.1 ms big-core residency + cpu0 takes the SPIs, GPU irq "router 0"), counters on 128-byte
lines (0215 put all 8 CPUs' counters in one cache line, written on every idle entry), WFI lateness as a baseline.

## 5. How the pieces interact

Gunyah (inference, labelled as such; consistent with aston's finding and with the DT): HLOS `smc` CPU_SUSPEND traps to EL2
(vPSCI). A standby request blocks the vCPU like a trapped WFI but records its state vote; when every vCPU on the physical core
is blocked, Gunyah's idle path suspends the physical core with the deepest voted state (and, in OSI mode, cluster/APSS states
from the last-man vote). A trapped WFI votes nothing deeper than WFI. Gunyah wakes the vCPU on a pending virtual interrupt,
including its virtual timer deadline (CNTV, 0005 virtual-timer-only), and the vGIC delivers SPIs/IPIs as for WFI.

XNU hooks (built tree `.cache/xnu-work`):
- `cpu_idle()` osfmk/arm64/cpu.c ~491-670: proximate-timer WFE path (`cpu_proximate_timer` -> `SetIdlePop`), `cpu_idle_notify`
  (ArmCpu processor_idle, only with diag=1: not active), `idle_timer_notify`, `platform_cache_idle_enter`, `dsb sy`, **WFI** (the
  one line 0074 replaces), `ClearIdlePop(TRUE)` (rewrites `setPop(rtcPop)` unless the timer is pending), `cpu_idle_exit(FALSE)`.
- `SetIdlePop/ClearIdlePop` osfmk/arm/rtclock.c 412-470: with `cpu_idle_latency` = 50 us the decrementer fires 50 us before
  `rtcPop`; a deadline closer than that is waited out in WFE.
- Timer/decrementer after the state: nothing to re-arm (standby, timer always-on). Wake after the timer: about exit latency 129 us
  minus the 50 us early pop, so a cpu 1-5 timer is ~80 us later than with WFI (Linux has the same behaviour).
- GIC state: untouched (vGIC, standby). Per-CPU context: retained, no save. Caches: no OS maintenance for a standby state.
- MPIDR: Aff2 = cluster (0x0..0x500 cluster 0, 0x10000/0x10100 cluster 1), used to pick min-residency 560 vs 686 us.
- Diagnostics already in tree: 0039 `wuji-stall: cpus` (0074 adds `ret=1` for a CPU inside CPU_SUSPEND), BootLog `[idle] enter`
  (sheng_idle_enter), governor busy (recount; retention time is idle time, unchanged), 0042 Gunyah watchdog + wuji-autoreset.

## 6. Step 1 code plan (exact)

Series: append `0074-wuji-cpu-core-retention.patch` after `0073-unixnu-realtime-computation-clamp.patch` in
`patches/xnu-12377/series`. It touches only existing files (no new compile units):

1. `osfmk/arm64/cpu.c` (+3 lines): `extern void pandora_idle_wfi(unsigned cpu, uint64_t pop);` after `extern boolean_t idle_enable;`
   and in cpu_idle
   ```c
   		__builtin_arm_dsb(DSB_SY);
   #if 1 /* wuji SM8850 (0074, data-a-live 0215): the DT's core "ret" state when the next timer is far enough, else WFI */
   		pandora_idle_wfi(cpu_data_ptr->cpu_number, cpu_data_ptr->rtcPop);
   #elif HAS_RETENTION_STATE
   ```
   (data-a-live used `#if defined(PANDORA)`; wuji's convention is `#if 1 /* wuji SM8850 */` as in wuji_cpu.c.)
2. `osfmk/arm/wuji_cpu_idle.c` (0215 block rewritten, rest unchanged):
   - `WUJI_F_CPU_RETENTION 0x00400000u`, `PIDLE_MASK 0x3e` (cpus 1-5). `pandora_idle_start` reads `wuji-f`; mode = bit set; the
     0215 `pandora_idle=` arg still overrides if ever given. Start line:
     `PANDORA IDLE: core retention on (wuji-f 0x400000; DT "ret" 0x4 on cpus mask 0x3e when the next timer is at least 560 us / 686 us away)`
     or `PANDORA IDLE: WFI only (...)`.
   - `pandora_idle_wfi`: unchanged decision (mode, mask, `pop - now >= min-residency`), `in_ret` flag around the SMC; on success
     counts ret, time, `short` (< min-residency), `late-ret` (> 1 ms after rtcPop, max kept); 3 wakes > 50 ms late -> mode 0
     (aston); 8 refusals -> mode 0 (0215). Else `near` (timer too close) and WFI, with `late-wfi` (> 1 ms) as the baseline.
   - Counters in `struct pidle_cpu` aligned(128), one per CPU.
   - `pandora_idle_log` (already called each governor line by 0056): the old first line unchanged in format, plus
     `PANDORA IDLE: near short late-ret late-wfi max-late-us: 0: n s l w m ... | late stops N`.
   - PSCI feature labels fixed (bit 0 OSI, bit 1 extended).
   - `wuji_cpu_stall_text` (0039): `ret=%u` per CPU.
3. `board.toml` for the test boot: `wuji-f=0x56200af` (b10's 0x52200af | 0x400000; same length, 991/1000).
4. `porting.toml`: feature-gate list (line 47) add "0x400000 WUJI_F_CPU_RETENTION (b11 P6: core ret on cpus 1-5; unset = WFI as
   before; formerly WUJI_F_GPU_NO_SERIAL of the out-of-tree DCVS set, which already must renumber after b10 took 0x40000000 and
   0x80000000)"; cpu area finding with the boot result.

Host checks done here (build recipe from `tree/build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/osfmk/DEVELOPMENT/*.o.json`, outputs
to the scratchpad): old and new `wuji_cpu_idle.c` and `cpu.c` compile rc 0, warnings identical (4 toolchain warnings each).
`git apply --check` passes on the current tree (which equals 0011+0014+0039+0040+0042 applied in series order). Section growth:
wuji_cpu_idle.o `__text` 2284 -> 2928 (+644), `__cstring` 652 -> 802 (+150), `__bss` 512 -> 1608 (+1096); cpu.o `__text` +8.
Disassembly: the SMC is `x0=0xc4000001, x1=0x4, x2=x3=0`; the mode load is `ldapr`.

## 7. Test (RAM boot only)

Base: b10 is committed as 02b6013 (wuji-f 0x52200af; apfs-132 idle system ~2.65 W vs ~3.69 W on apfs-131), so boot B can be
the apfs-132 numbers plus a fresh control run. 0074 applies on 02b6013 (no file it touches changed in that commit).
Ride in a perf batch with low-risk items (memory "batch feature tests"); 0x400000 is the off switch, so the same image boots
both ways. LIMIT > autoreset as usual.

- Boot A: `wuji-f=0x56200af`, >= 600 s with a >= 3 min untouched stretch (screen on) and a touch stretch.
- Boot B (control, same image): `0x52200af`, same script. Compare `wuji power:` median sys mW over the quiet stretch
  (perf-b1-impl.md: ±0.25 W per row, average many rows; unplugged dQ mW is the cleanest) and the governor/temperature rows.

Expected lines (A), every governor line:
```
PANDORA IDLE: ret x average / wfi: 0: 0 x 0 us / N 1: R x A us / W ... 6: 0 x 0 us / N 7: 0 x 0 us / N | mode 1, refused 0 (last 0)
PANDORA IDLE: near short late-ret late-wfi max-late-us: 0: 0 0 0 L 0 1: n s 0 L m ... | late stops 0
```
Pass: boot to home and 600 s as B; `mode 1, refused 0`; R > 0 on cpus 1-5 with A in the ms range in the quiet minutes
(data-a-live: 10-20 ms); late-ret per CPU of the same order as late-wfi; `late stops 0`; no `wuji-stall` with `ret=1`; touch and
animation feel unchanged (cpu0 keeps WFI). Power: any drop in quiet sys mW counts; estimate 0.05-0.15 W for 5 cores (estimate,
not measured; perf-power's 0.15-0.4 W includes the cluster states).
Judge: `short`/R > ~50 % on a CPU = retention mostly wasted there (input for the step-2 predictor). R = 0 with `near` large = the
timer is always near (as aston boot 9) -> look at `[idle] enter` rates.
Fail -> next boot 0x52200af: refused > 0 or mode 0, late stops > 0, a hang/stall with ret=1, Gunyah watchdog reset, or a UI
regression. A stall that the stall report pins on a ret=1 CPU is a Gunyah wake problem: keep WFI and report it.

## 8. Later steps (each its own boot, after step 1 passes)

1. Step 2, all cores (data-a-live parity): `PIDLE_MASK 0xff` (code change) plus a per-CPU predictor in the spirit of Android's
   LPM governor and Linux teo: after 4 consecutive short entries, WFI for the next 32 idles (counted). Optionally arm the
   decrementer exit-latency (130 us) earlier before CPU_SUSPEND (`ml_set_decrementer`, ClearIdlePop restores) if step 1 shows
   timer overshoot.
2. Step 3, cluster `ret-pll-off` 0x1000054 when the next timer is >= 9144 us. Official order: (a) aston's platform-coordinated
   vote (default PC mode; every CPU asks the composite state, the firmware drops the cluster when all have asked; -2/-3 ->
   cluster state off for good); (b) if refused, OSI as Android does: `SET_SUSPEND_MODE(1)` once, per-cluster atomic idle count,
   only the last CPU passes the composite state, DENIED (-3) on a race -> WFI. data-a-live's analysis (PLAN.md:559-561): little
   value while services keep a core of each cluster busy; measure first with step 1's counters (how often all of cpus 0-5 are in
   ret at once).
3. Step 4, `apps-pc` 0x200c354: needs the HLOS side of RPMh: apps_rsc sleep/wake TCS flush and next wake-up written before the
   domain goes down, and PDC programming for wake interrupts (GIC is off in APSS collapse; non-PDC SPIs would be lost). Not
   before an RPMh RSC driver exists. Also check that no non-coherent DMA buffer depends on a dirty L2 line staying in cache (GPU
   without hw coherence, UFS, Wi-Fi arena): cluster/APSS collapse writes dirty lines back at new times.
4. Measurement aid (optional): `qcom,power-telemetry` (PMIC SDAM, under cluster-pd2) gives per-rail power; wuji already has
   bus-aware SPMI access (WujiBt.cpp), so a read-only CPU-rail reader would beat the ±0.25 W battery rows.

## 9. Risks (step 1) and mitigations

| risk | why low/medium | mitigation |
|---|---|---|
| vCPU never resumes from CPU_SUSPEND (hang) | data-a-live: 8 cores, 100+ kernels, 0 refusals, no hang recorded | cpu0 never enters ret (logging, watchdog ping, autoreset keep running); 0039 stall text `ret=1`; Gunyah watchdog 30 s; bit off |
| lost or late timer wake-up | no local-timer-stop, arch_timer always-on, standby type; Gunyah wakes on vtimer | late-ret vs late-wfi counters; 3 wakes > 50 ms late -> WFI |
| lost IPI / device interrupt | same wake rule as WFI (masked pending interrupt ends both); IPIs are SPIs (armcpu-spi-ipi=1) | same counters; device SPIs route to cpu0 (not in mask) |
| latency (exit 129 us DT) | only cpus 1-5, only when the next timer is >= 560 us away | `short` counter; touch/GPU/display IRQs on cpu0 unaffected |
| cache maintenance | standby: context and caches are the hypervisor's/firmware's job | none needed in step 1; watch DMA drivers in steps 3-4 |
| watchdog | APSS msm-watchdog is not running (XNU never pets it, boots last 600+ s); Gunyah vWDT pinged by a cpu0-capable thread | none |
| refusal / wrong state id | 0x4 accepted by the same SoC's PSCI (1.1, features 0x3) on data-a-live's phone | 8 refusals -> WFI; `last` error logged |
| SMC trap cost | a few us per entry, <= ~750 entries/s per CPU | counters show entry rates |

## 10. Side findings for the lead

- **b10-impl.md fallback values are wrong.** l.68 "add wuji-f 0x40000000 -> 0xd2200af" and l.69 "add 0x80000000 -> 0x152200af":
  0x52200af | 0x40000000 = **0x452200af**, | 0x80000000 = **0x852200af**. 0xd2200af sets 0x8000000 and 0x152200af sets
  0x10000000, which nothing in wuji-align reads, so those fallbacks would silently change nothing. (This is also why P6 does not
  use 0x8000000 or 0x10000000.)
- PSCI_FEATURES(CPU_SUSPEND) bit labels swapped in 0215/0220 (fixed in 0074; cosmetic at 0x3).
- The `PANDORA IDLE: core retention on` start line in today's tree is false (fixed in 0074: it prints the real mode and mask).
