# b11a anomalies: A idle CPU / power, B AKS storm, B USB loss, B "no return"

Read-only analysis. Sources: captures apfs-133-b11a-A, apfs-133-b11a-B, apfs-132-b10-1 (console-wuji.txt, decoded/*/slots.txt,
latest.txt), the Mac's own unified log (`log show`, USB/icdd/usbpowerd), read-only adb on the tablet in Android (uptime, boot
history, logcat). No files in wuji-align touched, no boot/flash. The tablet left Android during the analysis (back in iPadOS at
00:24), so the iPadOS unified log was not pulled; for RAM-only boots it would not persist anyway.

## Summary

| # | finding | cause | b11a? | confidence |
|---|---|---|---|---|
| 1a | A "idle" is not idle: the display was on from 265 s to the end, backboardd composited ~192 submissions/s, GPU 41-42 % every 30 s | the synthetic lock at 260 s turned the panel off, then the display came back on by itself at 264.9 s (no button, no touch); the apfs-132 baseline (2.65 W) is a display-OFF window after a human power press at 303 s | display wake: unknown, seen in A and B alike; not shown to be b11a | high (display state), unknown (wake source) |
| 1b | cpu0 18 %, cpus 6/7 10 %, cpus 1-5 0-6 % | real work (backboardd/UI) moved off cpus 1-5 onto cpu0 and the P cores when cpus 1-5 use retention (0074) | yes, 0074 | high for the shift, medium for the mechanism |
| 1c | thermal service loops? | no: pull-only, ~1 read / 5 s by thermalmonitord, no kernel thread | no | high |
| 2a | AKS selector 17 storm in B | a user-space daemon polls aks_get_device_state ~500/s from ~90 s on, right after one unsupported selector-31 call; caller not identifiable from current counters | not shown; no b11a path touches AKS | medium |
| 2b | B USB VBUS 0 from 125.4 s | host side / physical: the tablet was unplugged (screen touched during handling) and another device was plugged into the same Mac port | no | high |
| 2c | low-battery guard | logged only `on` and `100% ... ext 0 -> idle (hits 0/0)` at 336 s; correct (100 %) | no | high |
| 3 | B "did not return" | it did: Android booted at 23:52:30 on schedule, unplugged; USB came back at 00:12:22 | no | high |

## 1. A: what keeps cpu0 ~18 % and cpus 6/7 ~10 %

### 1a. The display was on (the baseline was display-off)

- All three boots: `audio: lock-sound press: 1` at 260.301 (WujiAudio lockSoundThread, synthetic 300 ms power press), panel off ~263 s.
- apfs-132: human `wuji buttons: pressed 0x2` at 262.732 (wake) and again at 303.134 (sleep) -> `display off` 304.461,
  `request_power_change ... powerstate 0` 305.255. From then GPU `busy 0.0% ... 0 submissions`, governor `2 3 3 3 1 1 | 0 0 %`,
  `sys` ~2.3-2.6 W. That is the 2.65 W baseline: display off.
- A: no button and no touch after boot (touch `0 publishes` all run), yet `request_power_change ... powerstate 1` at 264.907,
  `display on` 264.979, `panel on ok` 265.155. B: the same at 265.754/265.814. From then GPU `busy 40.8-42.3%`, 5760-6015
  submissions per 30 s, `client 0 (backboardd) fence waits in 30 s: ... 28.8-29.4k` every 30 s until 574 s. backboardd is the
  only steady GPU client (SpringBoard tens of fences a minute).
- Same UI load in apfs-132 while its display was on (90-240 s): GPU 41-42 %, 5756-5997 submissions / 30 s. Display-on `sys` rows:
  A 186-246 s 5.14 / 4.38 / 3.74 W, apfs-132 186-216 s 4.96 / 4.99 W. No regression in watts is visible display-on vs display-on.
- So the 4.7 vs 2.65 W comparison is display on vs display off. Open item: what turned the display back on at ~265 s in A and B
  (apfs-132 cannot tell, the human pressed first). Not traceable from kernel logs; needs backboardd/SpringBoard's wake reason
  (unified log, or a persisting boot). Candidates, none evidenced: a power-source / notification wake, the synthetic press being
  seen twice. It appears in the control B too, so it is not 0074; thermal/guard cannot be excluded without the wake reason.
- Pre-existing, not b11a: with the display on and nothing changing, backboardd composites continuously (~192 submissions/s,
  GPU 41 %). That is the biggest display-on idle cost and worth its own look (vsync=120 vsync-fixed=1).

### 1b. Retention (0074) moves the work from cpus 1-5 to cpu0 and the P cores

Idle entries per second per CPU from BootLog `[idle] enter=` (slots.txt, 2 s resolution):

| window | cpu0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 |
|---|---|---|---|---|---|---|---|---|
| apfs-132 150-210 s (display on, WFI) | 2260 | 2191 | 2189 | 2163 | 2210 | 2170 | 2186 | 2195 |
| B 66-90 s (WFI, before the storm) | 2631 | 2666 | 2476 | 2621 | 2619 | 2780 | 2827 | 2936 |
| A 66-90 s (ret on) | 2007 | 1750 | 1486 | 1153 | 806 | 569 | 1724 | 1721 |
| A 150-210 s | 1691 | 1387 | 698 | 297 | 105 | 45 | 1584 | 1595 |
| A 450-510 s | 1647 | 1429 | 668 | 270 | 101 | 39 | 1565 | 1567 |

- With WFI (apfs-132, B) the load spreads evenly over all 8 CPUs; with ret (A) it cascades 1 > 2 > 3 > 4 > 5 and cpus 4-5 are almost
  never woken. Governor busy with the same display-on UI load (both at 219 s): apfs-132 `10 11 11 9 5 3 | 1 0 %` (sum 50, P 1 %),
  A `19 6 3 1 0 0 | 11 10 %` (sum 50, P 21 %). Same total work, moved to cpu0 and the big cores.
- Cost: domain 1 (P) windows in A 80 % at levels 6-11 (`level 8 (1747 MHz)`), apfs-132 75 % at levels 0-5 (768 MHz). Running UI work
  on the P cores at 1.7 GHz likely costs more than retention on cpus 1-5 saves (b11a's own estimate for ret: 0.05-0.15 W). Not
  measurable at row level here.
- Not an accounting artifact: cpus 1-5 show ~0 % busy while in ret (ret time counted idle, correct); cpus 0, 6, 7 never enter ret
  (mask 0x3e; `ret 0 x 0` there), so their busy is real execution. cpus 6/7 wake ~1250/s (75k WFI / 60 s) and are 10 % busy;
  in apfs-132 they woke ~2200/s at 0-1 % busy: in A they run threads, not just timers. Kernel threads are not the load
  (`kernel threads: 401 ms of CPU in 10 s` in A, 627 ms in apfs-132); the GPU client rows point at backboardd.
- `short` ret exits (woken before min-residency): cpu1 27908 of 57172 (49 %), cpu2 33 %, cpu3 24 %, cpu4 18 %, cpu5 21 % - at
  b11a-impl's own "retention mostly wasted" line (> ~50 %) on cpu1. late-ret 0, late stops 0, refused 0: no wake-safety problem.
- Mechanism (inference): an idle E core in ret is slower to answer the scheduler's wake IPI (software-pended SPI under Gunyah,
  b11-check's "IPI blind spot") than a WFI core, so threads queued on cluster 0 are taken by cpu0 (shares the pset run queue, never
  in ret) or are placed on the P cluster while the E cores look busy/dispatching; fewer threads on cpus 2-5 then also means fewer
  timers armed there, which reinforces the cascade. data-a-live saw the same picture ("big-first scheduling put all the work on
  the big cores"). Edge steal counters read 0 (`[edge] steals E took 0 P took 0`), so they do not discriminate.

### 1c. Thermal service

- WujiThermalLevel is pull-only (sValues on thermalmonitord's call, rate-limited by gMinIntervalAbs; no timer, no thread).
  A: `open 1 by pid 60` 63.894, `level 1 ... reads 1` 63.894, `level 0 ... reads 2` 68.895: ~1 read per 5 s from thermalmonitord.
  No level line after 68.9 s in A, none at all in B (level stayed 0). Not a loop, not a CPU cost.

## 2. B: AKS selector 17 storm, VBUS loss, guard

### 2a. AKS selector 17

- Selector 17 = `aks_get_device_state` (NativeKeyStoreEvents.cpp kSelDeviceState; DER set of ss/sls/...; answered always the
  same: unlocked, aks-sls=3). Counted by KeyStoreProbe.cpp native_aks_call; the row has no pid.
- Time series (slots.txt, X1): B 17:1333 at 88 s, 1403 at 90 s, 1997 at 92 s, 2972 at 94 s, then a flat ~500/s (3000-3500 per 6 s)
  to 564 s (244055). In the same 90-92 s step selector 31 goes 11e -> 12e (an unsupported selector, answered with an error;
  no NativeKeyStoreEvents version, UniXNU or pudding vendor copy, handles 31), opens 143 -> 146, selector 7 +7.
  A at 90-92 s: opens +1, selector 7 +3, no selector-31 call, 17 stays flat (1348 -> 1528 by the end).
  Earlier boots: the largest 17 count in any capture is 36074 (apfs-45, touch loop); 244055 is unique.
- So some daemon started at ~90 s in both boots; in B it also called selector 31, got an error, and then polled device state at
  ~500 Hz for the rest of the boot (E cores 20-50 % busy, scattered: `24 11 20 26 20 20 | 4 1 %` at 339 s).
- Not correlated with USB loss (starts ~35 s before it), not with thermal (B's level never left 0 - no level line; the thermal
  service answers the AppleSMCSensorDispatcher user client only, not AKS), not with the guard (100 %, idle), not with 0074 (off in B).
  The caller cannot be named from these logs (no pid in X0/X1, RAM-only boot, no unified log).

### 2b. Why VBUS went to 0 (host side, physical)

- Tablet: `wuji power:` rows every 30 s at x6.28 (66.28, 96.28 with usb 4.69 V 1.29 A), then an off-schedule row at 125.449 with
  `usb 0 uV 0 uA icl 100000` (a refresh driven by the charger change), then 0-8 mV to the end. Touch contacts at 125.262-126.161
  (`down 0 at 1590,1126`, `down 2`, the only touches of the boot): the tablet was handled at that moment.
- Mac unified log (icdd/usbpowerd, port location 0x2122000): `Lenovo TB324ZC XNU` added 23:43:01.328 (= `host configured` at
  41.476 s, so uptime 0 = 23:42:19.85), **removed 23:44:25.377 = 125.5 s uptime**; 7.6 s later a different Android device
  (`SM8250-MTP`, other serial, adb interface) was added on the **same port** and stayed until 23:56:03; then a `USB Audio Device`
  on that port until 00:12:02; the tablet (Android adb) came back at 00:12:23.
- So the cable was moved from the tablet to other devices. Nothing in WujiBattery/guard can switch VBUS off (the guard only reads,
  and its only action is the reset path, never reached). Not b11a.

### 2c. Guard

- B: `wuji battery guard: on (...)` and `100% 4495 mV 79 mA ext 1 -> idle (hits 0/0)` at 36.284; `100% 4408 mV -1875 mA ext 0 -> idle
  (hits 0/0)` at 336.289. Nothing else (no critical / would reset / fast / grace / sync). Correct: 100 % (uAh 7391 -> 7091 mAh), 4.39 V.
- A: the same `on` line and `ext 1 -> idle` rows. Battery temperature in B rose 32.5 -> 38.5 C (unplugged, ~8 W from the battery).

## 3. Did the warm reset land in B?

Yes. Android (read-only adb, 00:18-00:19):
- `/proc/uptime` 1593.6 s at epoch 1797437944 -> Android kernel start 23:52:30; `persist.sys.boot.reason.history` newest entry
  23:52:35. B's kernel started ~23:42:20, autoreset at 601 s -> 23:52:21; A came back 606 s after `fastboot boot`, B's equivalent
  is 23:52:43. On schedule.
- logcat events: `battery_status [3,2,1,0,...]` at 23:52:38 (discharging, **plugged 0**), `battery_level [98,4387,393]`;
  next status `[2,2,1,1,...]` (charging, plugged) at 00:12:23; UsbPortManager/UsbDeviceManager `USB port changed`,
  `USB_STATE=CONNECTED/CONFIGURED` at 00:12:22-23 - the first USB connection of that Android boot.
- No Android reboot after 23:52:30 (uptime), so the "force reboot" did not restart Android; reconnecting the cable at ~00:12 is what
  made it visible. bootreason "bootloader" is the same in A (it carries over from the cycle's `reboot bootloader` before
  `fastboot boot`; the PSCI warm reset does not change it) and says nothing here.
- No difference in USB/charger/bootloader behaviour is needed to explain B: the tablet booted Android unplugged, and the cycle
  waited on a cable that was attached to another device.

## 4. Is b11a the cause, and fixes

1. **0074 retention: yes, it causes the cpu0 / P-core shift** (A vs B pre-storm vs apfs-132; high). It does not cause the higher
   watts reported (display on vs off), but it likely costs power rather than saves it (P cluster at levels 6-11).
   Fix: keep 0x400000 off (0x5a200af) as the default. Before re-trying ret:
   - add an IPI-wake measure to pandora_idle_wfi (count ret exits with no expired timer = interrupt/IPI wakes, and the time from a
     SIGP to the target leaving ret if the 0039 counters can carry it) to confirm the mechanism;
   - gate ret with P6 step 2's predictor (enter only when the CPU's recent idle durations, not only the next timer, exceed the
     residency, e.g. average of the last 8 idles >= 2-5 ms; stop ret on a CPU whose short/ret > 40 %), or try the mask on cpus 4-5
     only, and accept it only if the `[idle] enter` distribution stays even and P busy stays ~1 % with the display on.
   - judge power with display-on windows against display-on windows (or both display-off after the same power press).
2. **Display wake at ~265 s (A and B):** not attributable yet. Fix for the measurement: make the cycle's quiet window display-off
   deterministically (a second synthetic press after the wake, or the lock press later), and capture backboardd's wake reason in a
   persisting boot (log-sys with data persisting) to see who turned the display on.
3. **AKS storm (B):** no b11a link found (medium). Fix: in KeyStoreProbe.cpp's native_aks_call add attribution: pid + p_comm of
   every selector-31 caller and of the selector-17 caller when its rate exceeds ~50/s (one console line, rate-limited), so the next
   occurrence names the daemon; then name selector 31 from libaks/MobileKeyBag and answer it (or return what the daemon accepts) so
   its error path does not loop. Report to UniXNU/sheng (official component) once named.
4. **USB loss / "no return" (B):** not b11a, nothing to fix in the image. Cycle script: before declaring "did not return", check
   whether the expected serial's port shows a different device (Mac icdd/usbpowerd) and record Android's uptime / boot history
   after reconnect; keep the tablet's cable dedicated during a cycle.
5. **Guard / thermal service:** behaved as designed in both boots; no change needed.
