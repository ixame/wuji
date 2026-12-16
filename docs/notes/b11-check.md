# b11 adversarial check: b11-p6-design.md (core retention) and b11-next-design.md (USB/AppSync, thermal, low-battery halt, mic)

Design review only. Nothing in ~/code/unixnu/wuji-align was edited. Evidence: refs (data-a-live d2c7089, UniXNU-aston b8832d7,
UniXNU-sheng 639d6a0, pudding 6571dfc, pr-sheng183, UniXNU 46e7331), the built xnu-work tree
(UniXNU/out/wuji/.../tree/.cache/xnu-work), wuji-align patches/package, captures apfs-104/130/131/132, scratchpad mnt-ncm (24A446).

**Premise correction.** The task text says b10 is uncommitted and booting. That is out of date. wuji-align is clean at
02b6013 ("wuji b10: ..."), and captures/apfs-132-b10-1 holds the b10 boot (cmdline len 991, wuji-f=0x52200af). Both designs
already assume 02b6013 as the base.

---

## 1. Blocking conflicts between the two designs (fix before implementing either)

| # | conflict | evidence | resolution |
|---|---|---|---|
| C1 | **wuji-f 0x400000 is claimed twice**: P6 uses it for WUJI_F_CPU_RETENTION; next §1 uses it for WUJI_F_POWER_GUARD and "keeps 0x08000000 for P6" | b11-p6-0074 patch `#define WUJI_F_CPU_RETENTION 0x00400000u`; next-design §1 table | P6 keeps **0x400000**: its patch is built, test-applied and disassembled with that value. Thermal 0x800000, AppSync 0x20000000, mic 0x10000000. 0x8000000 stays unassigned, because the redesigned guard needs no bit (§4). If next's B11a value 0x25e201ae were used with 0074 in the tree, it would switch retention on by accident |
| C2 | **Patch number 0074 is used twice** (P6 0074-wuji-cpu-core-retention; next 0074-sheng-appsync-runtime) | both designs | P6 = 0074; appsync runtime = 0075, user trust = 0076; later patches follow |
| C3 | **b10-impl.md fallback values are wrong** (P6 §10, confirmed): 0x52200af\|0x40000000 = 0x452200af, \|0x80000000 = 0x852200af; the note says 0xd2200af and 0x152200af, which set 0x8000000 and 0x10000000 | `python: hex(0x52200af\|0x40000000)` = 0x452200af | Correct b10-impl.md l.68-69 before anyone uses them. The values would otherwise switch on whatever b11 puts at 0x8000000 or 0x10000000 (with next's plan, the mic and its new LPASS writes). board.toml has no typo; it gives only the bit names |

Free-bit check (redone with grep over package/*.h, all 13 `"wuji-f"` readers, 0056 and 0071): the bits with no reader in
wuji-align are 0x10, 0x400000, 0x800000, 0x8000000, 0x10000000 and 0x20000000. next §1 is correct about them. Keeping 0x10 as
reserved is conservative, not required.

---

## 2. P6 (b11-p6-design.md): claims checked

Confirmed:
- data-a-live 0215 ran `pandora_idle_wfi` in place of WFI in `cpu_idle` (patch l.462-483). PLAN.md:462 records: "固件一次没拒绝" (the firmware never refused), little cores
  10-20 ms per entry, big cores 0.1 ms. PLAN.md:507 records PSCI 1.1 / 0x3. wuji's 0011 carries the file but not the cpu.c hunk.
  In apfs-130/131/132 every 60 s line has all zeros and `mode 1`, and the start line "core retention on" is false.
- PSCI_FEATURES bit labels: bit 0 = OSI, bit 1 = extended (pudding ArmCpu.cpp:56 says the same). The fix is cosmetic at 0x3.
- Built tree: SetIdlePop arms the decrementer `cpu_idle_latency` (50 us) before rtcPop. `cpu_proximate_timer()` = !SetIdlePop()
  sends near timers to the WFE path before the WFI line. ClearIdlePop(TRUE) leaves a pending timer alone. The replacement is at the right line.
- pudding (official SM8850) is WFI only. aston's ArmCpu 0001 is a power-down hook for SM8550 (0x40000004 + reset vector), and on
  boot 9 it made no requests. P6's choice (data-a-live mechanism plus aston's safety rules) is the evidence-based one.

Refuted or weakened (none of them block step 1):
- **"data-a-live = Gunyah, same platform"** is inference. data-a-live's own SWEET_LESSONS.md:24 lists Gunyah as "要查" (to check).
  It is very likely, because SM8850 HLOS always runs under Gunyah, but the design should label it as inference, as it does elsewhere.
- **The big-core 0.1 ms number**: data-a-live gives its own reason, "大核优先把活都放在大核上" (big-first scheduling put all the
  work on the big cores). That is a scheduler effect, not a property of the state. Excluding cpus 6-7 is still fine for step 1, but the
  0.1 ms figure says nothing about cluster 1 on wuji.
- **IPI mechanism differs from data-a-live.** wuji sends IPIs as software-pended SPIs (armcpu-spi-ipi=1, pudding README: SPIs
  1008-1015). data-a-live used SweetGIC. So "same wake rule as WFI" for IPIs has no SM8850 device evidence. Impact is limited:
  cpus 1-5 share cluster 0's pset run queue with cpu0, which never enters ret. A lost IPI to a ret core is mostly picked up by cpu0's
  next thread_select. Only bound threads and xcalls would wait, until that core's timer or the 0042 watchdog. The stall text `ret=1`
  covers this. No code change needed; list it as a known blind spot.
- **`PIDLE_NO_POP` is dead code.** setPop goes through deadline_to_decrementer, which caps at DECREMENTER_MAX (0x7fffffff), so rtcPop is
  never EndOfAllTime. It is always at most now + ~89-112 s. The check is harmless, so it can stay.
- **Power verdict resolution.** The expected gain of 0.05-0.15 W is below the ±0.25 W noise of one `wuji power:` row. apfs-132's
  plugged rows swing 2.2-6.6 W in "sys" within minutes. A plugged A/B at row level will likely be inconclusive. Use unplugged
  windows of at least 5 min and compare the summed dQ (uAh, 1 mAh quantum, ~0.05 W at 5 min) at a similar battery temperature.
  BootLog keeps logging without the cable.

Hazards specific to Gunyah (inference, labelled):
- sheng's bring-up patch (cpu.c, IDLE_PROXIMATE_TIMER_WFE) records that WFI in the proximate-timer path stalled the whole board
  ("every core went to sleep and nothing woke the system again"). Gunyah has shown at least one case where a blocked vCPU missed its
  timer wake. P6 only suspends when the timer is at least 560 us away, never in the proximate case. Its safety net still needs
  cpu0 to stay outside the mask, so **never widen PIDLE_MASK to cpu0 in step 2** without new evidence. aston has the same rule.
- cpu0 also runs the Gunyah watchdog ping thread (0042) only by scheduling, not by pinning. If cpus 1-5 hang in ret and cpu0 then
  waits on an xcall, the 30 s watchdog resets the device. That is an acceptable failure mode for a RAM boot and is already in P6's fail list.

Shutdown and reset paths with P6 on:
- autoreset (0035 `wuji_autoreset_now`) calls SYSTEM_RESET2 from whichever CPU runs the thread. Other vCPUs in a standby
  CPU_SUSPEND are legal at SYSTEM_RESET/OFF time (PSCI), and Gunyah resets the VM/system. 0069's audio quiesce and the log flush
  run before the reset on a running CPU. No interaction.
- Panic: Debugger xcalls wake ret cores like WFI cores, or time out and continue. The panic log flush (BootLog) runs on the
  panicking CPU. No interaction.
- launchd shutdown (reboot syscall, opt 0x8) is held by 0016 and then warm-reset by 0035 (see §4). No CPU path is involved.

Verdict: **implement P6 step 1 as designed (0074, 0x400000, cpus 1-5).** Two edits to the test plan: unplugged dQ windows, and
comment the PIDLE_NO_POP check as a no-op. Steps 2-4 stay deferred. The mask never includes cpu0.

---

## 3. next-design: claims checked

### 3.1 USB + AppSync: confirmed with one caveat
- Pins: sha256 of installd, backboardd and SpringBoard in mnt-ncm equal UniXNU scripts/appsync/build.py PINS (checked again here).
- sheng's two patches gate on `appsync` in 1 + 4 places (runtime kern_exec.c:12; trust appsync_trust.inc x2, kern_exec.c,
  ubc_subr.c). The anchor (the `[bluetooth-runtime] library=` printf and native_cryptex_os_view) exists in wuji 0071/0052.
- **Caveat (not in the design):** apfs-104 proved XDCI with `wuji-f 0x100` *alone*. Wi-Fi (0x2/0x20000, own SMMU arena), audio,
  BT and DPU were all off. B11 would be the first run of 0x100 next to the current feature set (SMMU contexts, IRQs, the apps-RSC
  TCS budget). Plan pairing first and install second, so a failure can be attributed.
- Also first-time on wuji: three unions over /usr/libexec (wifi-bin 0062, BT 0071 executables, AppSync libexec) and two over
  /usr/lib. sheng runs the same stack, which is acceptable official evidence.

### 3.2 Thermal level: confirmed, first run on iOS
- J820AP-Info.plist generalProductConfig.usesSMCSensorExchange = true (plutil, checked). The SDK's OSThermalNotification.h has non-macOS levels
  0/10/20/30/40/50 (checked). The unit conversion is required and correct.
- Trips match the tree: 0056 sets T_HAL 950, T_PAUSE 1120, T_PLUG 1140.
- Weakness: sheng's ThermalLevel is host-tested on macOS only, so this is the **first iOS run** of the service. Also,
  `pandora_cpu_tsens` reads tsens MMIO directly (rd32, no lock) from the user-client thread. That is safe only because tsens is
  always-on MMIO. Better: let wuji_cpu's 100 ms thread cache `hot[d]`/GPU in a global and have the service read only the cache, so
  nothing new touches MMIO. Cap the published value at 30 (Heavy) for the first boot. 40 (Trapping) on iOS may raise SpringBoard's
  thermal UI, which is not checked in the binaries. After P5, wuji pauses at 112 C anyway.

### 3.3 Low-battery halt: **premise refuted**
- Design claim: "Settings > Shut Down currently ends in PEHaltRestart(kPEHaltCPU) ... hanging; install a halt-only handler so it
  powers off". **Refuted by wuji's own patches and logs.** 0016 holds every reboot() syscall (`wuji-hold-reboot`, default 1, not on
  the command line), and 0035 then warm-resets 5 s later. Captures show `wuji-reboot: launchd[1] opt 0x8: (no message)`
  (opt 0x8 = RB_HALT, 4 times), then `holding`, then `wuji-autoreset: user space asked for a reboot at 735 s; PSCI SYSTEM_RESET2
  warm (features 0)`. Shut Down already ends in Android, safely, without unmounting. A PE_halt_restart handler would never be
  reached from that path, so the B11a pass criterion "Shut Down powers the tablet off" would fail by design.
- Design claim: on critical, `reboot_kernel(RB_HALT)` "BootLog clean_reboot pattern". **This is the known panic path, with three
  independent device records:**
  - wuji 6d639da: porting.toml:678, vfs_unmountall vnode_rele_ext usecount -1 on a wuji APFS root.
  - aston boot 5: "Every restart panicked in vnode_rele_ext ... sealed OS volume under the SystemOS union".
  - sheng porting.toml:949: low-battery shutdown panics.

  Also, BootLog's clean_reboot has **never run on wuji**. It needs `reset_ok`, and boot_reset_probe returns 1 ("spmi not probed
  (wuji)").
- Official fix candidate: aston-reboot-readonly-unmount.patch (vfs_subr.c: skip read-only mounts in the last unmount pass).
  It is not device-verified on aston ("No new device log is available"). It is the official route to a real orderly shutdown, but
  it is a separate experiment and must not be a dependency of the guard.
- Moving AtCriticalLevel from ≤2 % (sheng, official) to ≤3 % is a deviation with no evidence. powerd's reaction to the flag on
  iPadOS is also unknown: arm64 kIOPMPowerEmergency means a sleep, which wuji cannot do. Keep sheng's ≤2 % unchanged.

### 3.4 Microphone: feasible; two hazards added
- DMIC0/DMIC1 → TX DEC0/DEC1 on CODEC_DMA TX-3 confirmed (mixer_paths_canoe_qrd.xml handset-mic l.631-639).
- **Vote lifetime hazard:** WujiAudio.cpp `prm(false)` (l.763-766) releases WAR_HW_DCODEC and WAR_HW_MACRO when playback stops.
  With capture running (Voice Memos records and plays system sounds), a playback stop would unclock the TX macro under a live
  capture graph. The next TX register access could hang the bus. The votes need a refcount shared by playback and capture before any mic code.
- **Votes must be fatal for the mic:** sheng micPrm returns false unless the MACRO and DCODEC votes both return 0 ("register
  access needs the two votes"). wuji's playback prm() is "Non-fatal". The mic survey must not read TX/VA macro registers unless both
  votes succeeded, and it needs the TX core MCLK ladder (19.2 MHz couple-no, 9.6 MHz, attribute 0) as in sheng.
- Split the first mic boot: rails + pins + votes + read-only survey (compile-time dry), then capture graphs in the next boot.

---

## 4. Redesigned low-battery guard (replaces next §4.2)

- No iPadOS PE_halt_restart handler. No reboot_kernel, no unmount.
- WujiBattery work loop. Inputs as designed. Critical = no external power, discharging, uptime ≥ 120 s, and ≤ 3 % on 2 consecutive
  refreshes or ≤ 3450 mV on 3. Then a 60 s grace; cancel on external power. The AtCriticalLevel flag stays sheng's ≤ 2 %.
- Action: `sync` (kernel `sync(NULL,NULL,NULL)` only, on a kernel thread, bounded at 10 s), then the existing 0035
  `wuji_autoreset_now("low battery")`. That path does the log flush and SYSTEM_RESET2 warm reset, with SYSTEM_RESET as fallback. Every wuji boot
  ends this way today with Data intact, and Android then handles the empty battery with its own off-mode/low-battery shutdown.
  0035 must export a `wuji_autoreset_now`-style entry, or the guard sets a flag that the autoreset thread polls each second (simplest,
  no new export).
- Optional later: PSCI SYSTEM_OFF (0x84000008) after PSCI_FEATURES ≥ 0, with RESET2 kept as the fallback if it returns. SYSTEM_OFF has
  never been tried on wuji.
- Gate: none needed. The action is the same warm reset that ends every boot, and a false trigger costs one boot. The log row
  "would reset (dry)" can stay for uptime < 120 s. This saves 0x8000000.
- Settings > Shut Down: leave the 0016/0035 behaviour (reset to Android). A real power-off from Settings comes only after
  aston's read-only-unmount patch is proven on wuji (its own boot, item 6 below).

---

## 5. Ordered plan

| order | item | boot / wuji-f (from 0x52200af) | gate / notes |
|---|---|---|---|
| 0 | Housekeeping, no device: fix b10-impl.md l.68-69 (0x452200af / 0x852200af); record the bit map P6 0x400000, thermal 0x800000, AppSync 0x20000000, mic 0x10000000 (0x8000000 free) in porting.toml l.47; renumber patches (0074 P6, 0075/0076 AppSync) | none | prevents C1-C3 |
| 1 | **B11a: P6 step 1 + thermal level** (console on). A: 0x5e200af; control B, same image: 0x5a200af (thermal only). 991/1000 both | 2 boots | P6 as designed (§2 edits). Thermal with cached temperatures and a cap of 30. Thermal acts in the 40-100 s storm, P6 is judged on the quiet unplugged ≥ 5 min dQ windows, so they do not confound. Fail P6 → clear 0x400000; fail thermal → clear 0x800000 |
| 2 | Low-battery guard (§4 form) | rides in item 3's image, no bit | plugged boots only show rows; B11c drain test optional later |
| 3 | **B11b: USB pairing, then AppSync** (0x100 instead of 0x1): 0x25e201ae (P6 kept if item 1 passed; else 0x25a201ae), 992/1000, wuji-autoreset=900 | 1 boot | pairing/validate first, then install WujiCheck. Watch SpringBoard crash loop (0018 lines). **No Shut Down step** (expect hold + autoreset). First 0x100 + Wi-Fi/audio/BT combination |
| 4 | Persistence re-check: AppSync bits with 0x1 console back; the app still launches | folded into item 5 | |
| 5 | **Mic step 1**: refcounted MACRO/DCODEC votes (playback + capture), fatal votes for mic, rails L10B/L11B, LPI pins, TX MCLK ladder, read-only survey (dry by compile constant): 0x15e200af (+0x20000000 if AppSync passed) | 1 boot, console on | then mic step 2 (graphs 0x4007/0x4003, capture pump, Voice Memos) next boot |
| 6 | Experiment: aston-reboot-readonly-unmount.patch + a real reboot_kernel path (Settings > Shut Down → SYSTEM_OFF) | own boot later | needs a way to disable the 0016 hold without a new arg (code default or a reclaimed investigation bit 0x200/0x1000/0x10000/0x8000) |
| 7 | P6 steps 2-4 (predictor; cluster ret-pll-off; apps-pc + RPMh flush) | later | only after item 1's counters show ret share and simultaneous-idle data; cpu0 stays out of the mask |
| 8 | Optional B11c drain test of the guard | when convenient | BootLog only |

## 6. Drop list

- next §4.2 step 1: the iPadOS halt-only PE_halt_restart handler. It is unreachable: 0016 holds launchd's opt 0x8 and 0035 resets.
- next §4.2: `reboot_kernel(RB_HALT)` + 40 s PSCI fallback. It is the documented vnode_rele_ext unmount panic (wuji 6d639da, aston
  boot 5, sheng).
- next §4.5 B11a pass criterion "Settings > Shut Down powers the tablet off". The expected result is `wuji-reboot: launchd[1] opt 0x8`,
  then `holding`, then `wuji-autoreset: user space asked for a reboot`.
- Moving AtCriticalLevel to ≤ 3 %. Keep sheng's ≤ 2 %.
- next §1: POWER_GUARD as 0x400000 and "0x08000000 for P6". next §7: B11a as USB + AppSync + thermal + guard in one no-console boot.
  Thermal moves to the console boot with P6.
- next §5: one combined survey + capture mic boot (split it into two).
- Publishing thermal value 40 on the first boot (cap 30).
- P6: a row-level plugged power verdict (use unplugged dQ windows). Any idea of widening the mask to cpu0.
