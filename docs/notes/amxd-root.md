# audiomxd memory kills on apfs-125: adversarial synthesis of Hunts A, B and C

This was a read-only review: no edits, no adb, no boot. It is based on:
- captures/apfs-125-audsvc-1 (console.txt, console-wuji.txt, con.bin, decoded/untagged-292b521c/latest.txt);
- earlier captures apfs-105 to apfs-124;
- the wuji-align worktree (hal/ShengAudioPlugIn.c, patches 0068 and 0069, WujiAudio.cpp, stage-audio-runtime.py);
- refs/UniXNU-sheng 639d6a0 (porting.toml:901);
- the UniXNU arm64e series and device records;
- the three hunt reports (amxd-hunt-A/B/C.md).

> **Withdrawn in part (b10, 2026-12-16; evidence in b10-verify.md):** the reading "press=1 with requests=0 means audiomxd did not
> route the lock sound to ShengAudio" (Verdict bullet 1 and the paragraph at "There is one thing the dry design does expose") is
> withdrawn. The 260 s press never reached backboardd or SpringBoard in any decoded boot: iOS's IOHIDKeyboardFilter delays Consumer
> Power from a keyboard-conforming service by 150 ms (processLockKeyDelay) and drops a press released inside that delay, and the
> synthetic press was held 149-150 ms. audiomxd does route system sounds to ShengAudioDevice (apfs-131 87.1 s: the ConnectedToPower
> chime, SSID 1106, StartIO on ShengAudioDevice), where a second blocker stopped it: the real-time IO thread was refused
> (thread_policy_set, computation 1200000 > max_rt_quantum 960000 at 19.2 MHz). b10 fixes both (patch 0073; the 300 ms press minimum
> in ButtonProbe.cpp / WujiAudio.cpp). The memory-growth analysis below is unaffected.

## Verdict

**Most likely root cause.** audiomxd grows its own heap while idle. Allocation and freeing churn about 45 MB, and about 75 MB stays live. It crosses Apple's stock InactiveHard limit of 75 MB in 115 to 132 s.

The trigger is that one more HAL driver, ShengAudio, publishes one Thunderbolt-transport device. That device sits next to all of the system HAL drivers, which on this kernel are still visible through the overlay. audiomxd never adopts the device as a working route:
- requests=0, even after the lock press the dry design makes at 260 s (press=1);
- sets=0;
- it stays in the inactive band 140.

It keeps doing some work at idle that leaves heap behind. Static analysis cannot name which code path does that, so the bounded measurement below is required.

**What is not the cause** (refuted):
- the plug-in code;
- the kernel service, its rings, clock and time stamps;
- the dry/serve-loop design;
- the 75 MB limit;
- the AudioCapture and VirtualAudio sandbox denies;
- the mlock refusal;
- aonsensed.

## The claims, tested

| # | Claim (source) | Verdict | Why |
|---|---|---|---|
| 1 | The plug-in allocates nothing per call; it is byte-identical to sheng 639d6a0 (A) | **Holds** | Re-read: no per-call allocation; the unknown-property log and trace are de-duplicated and bounded. No throw entries (kind 8) in the 59-entry trace. |
| 2 | pid 116 grew without the service, so the service and IO path are not needed (A, B, C) | **Holds** | The ledger at the kill shows iokit_mapped 0. StartIO calls `connectService()` again (ShengAudioPlugIn.c:571). Any StartIO after publication at 129.9 s would have mapped the rings, so pid 116 never started IO once the service existed. |
| 2b | pid 116 is "the deciding point" and narrows the trigger to device-or-overlay (A) | **Overstated** | With `gControl == NULL` the plug-in still answers DeviceList/OwnedObjects with `kDevice` (ShengAudioPlugIn.c:289-292). The device only lacks the service-provided latency (`latencyFrames()` falls back). So pid 116 still had the device **and** the overlay. It removes the service from suspicion. It does not separate device from overlay. |
| 3 | 75 MB is the stock limit, so do not raise it (B, C) | **Holds** | J817, J818, J820 and J821 all set InactiveHard 75, ActiveSoft 200, priority 140, NoExcResourceDuringAudio. |
| 4 | The kills come from growth crossing a fixed limit, not from a switch to the inactive limit (C) | **Holds, stronger than stated** | All four ledgers read footprint **76801 KB**, which is exactly limit + 1 KB. If the limit had dropped from 200 to 75 MB while the footprint was already above 75, the kill would report an arbitrary larger footprint. Four identical values mean the footprint was rising through a limit that was already set to 75 MB. |
| 5 | The growth is heap churn: tag 2 is 116-118 MB resident against 75 MB internal, with reusable pages off footprint (B) | **Holds (plausible mechanism)** | Resident 141-143 MB against footprint 76.8 MB, and 477 MB private VM, fit freed-but-resident (reusable) malloc pages. It is churn plus net retention, not one large allocation. |
| 6 | The overlay hides the 8 other system HAL drivers (B, second candidate) | **Refuted** | The image count at the kill is **918**. The boot 107-109 audiomxd corpses, with no overlay and all system drivers, had **917**. 918 = 917 + ShengAudio. On this kernel the overlay **adds** a bundle and hides nothing. This matches the 0068 header ("the system's bundles still seen through the union"; marker BuiltinAudioPlugin.driver) and the arm64e `native-union-readdir-eof` and `native-union-getattrlistbulk` patches. |
| 7 | Sheng's documented condition is "the overlay hides the system HAL plug-in directory" (porting.toml:901), and wuji differs (C) | **Holds** | Wuji's audiomxd sees ShengAudio plus all 9 system drivers. BTAudioHALPlugin appears twice in the listing (the upper copy and the lower one through the union), at the same path. Sheng's working evidence (dea464ef, dby-w09, asteroids) was taken while audio was **playing**: the active state with its 200 MB soft limit. An idle leak there could have gone unnoticed. Neither point is proven either way. |
| 8 | apfs-124 ran audiomxd for 600 s with no kill (C) | **Unproven** | apfs-124 has **zero** audiomxd lines in con.bin and console.txt. The full kernel log (console.txt) starts only at about 203 s. In apfs-125, pid 116 is visible early only because of the plug-in's mlock line. What does hold: if an audiomxd had run and leaked in apfs-124, kills at about 310, 441 and 574 s would be inside the log window. None appear. So apfs-124 shows "no leaking audiomxd", not "audiomxd idled fine". |
| 9 | Boots 116-124 show no audiomxd kills while the ledger was on (B) | **Weak control** | Same caveat as #8, and boots 116, 117, 119, 121, 123 and 124 have no memlimit lines at all. The only audiomxd evidence before this batch is boots 107-109: audiomxd self-terminated every 30-130 s with "XPC timeout Server com.apple.coremedia.routediscoverer.xpc", backtrace `CoreMedia+0xf052c <- MediaExperience+0xdf3f0`. Route and MediaExperience trouble on wuji is older than ShengAudio. |
| 10 | The AudioCapture deny, VirtualAudio deny and mlock refusal are side effects (A, B, C) | **Holds** | The AudioCapture deny happens once per spawn, about 10 ms after exec. The VirtualAudio deny is ReportCrashService (pid 419, 442, 463) symbolicating the corpse after the kill. The mlock line only marks when the plug-in loaded. |
| 11 | aonsensed's 10 s respawn drives the leak (A, "unproven link") | **Refuted as the trigger** | aonsensed respawns every 10 s in apfs-124 too (39 lines), and apfs-124 has no audiomxd kill. |
| 12 | MNT_REMOVABLE or the storage class (C) | **Ruled out** | C's evidence stands. |

## Does the dry-boot design (amps off, service published) cause it?

**No.** There are three reasons:
1. pid 116 reached the same tag-2 size (116688 KB) before the service existed. Dry mode, the serve loop and the rings did not exist for it.
2. Dry and wet only differ after `ShengAudioStartOutput`, and that never ran (requests=0). The control page that audiomxd can see (magic, version, period/ring/lead frames, ticks_per_frame_q32 = 400 ticks/frame, anchor) is written the same way in both modes (WujiAudio.cpp:877-902).
3. 0069 (quiesce) only runs on reboot or panic paths.

There is one thing the dry design does expose. It counts on the 260 s lock press to produce a request. press=1 with requests=0 means audiomxd did not route the lock sound to ShengAudio: pid 372 was alive and connected at 260 s. That fits a device the routing layer does not use. It is a second symptom of the same fault, not a cause.

## Most likely mechanism, ranked

1. **(Most likely) The ShengAudio device, with no adopted route, sets off idle route and configuration churn in audiomxd** (VirtualAudio, MediaExperience or CoreMedia). The supporting signs:
   - a new device appears;
   - VirtualAudio sets `sact` on both streams;
   - 9 private selectors go unanswered (`siso exsm drte dsOr aerE cfsz evAd evAS dsHS`), and they are de-duplicated, so the call rate is unknown;
   - no request ever reaches the device;
   - audiomxd stays inactive;
   - the process grows about 0.6 MB/s.

   The route-discoverer XPC timeouts in boots 107-109 show this subsystem was already struggling on wuji.
2. **The system HAL drivers stay visible next to ShengAudio**, unlike sheng's documented state: BuiltinAudioPlugin has no Apple audio hardware behind it, and BTAudioHALPlugin is listed twice. This is a variant of mechanism 1, since only the device's arrival makes those drivers matter. It is not a separate cause: the overlay without a device has not been tested.
3. (Unlikely) A leak that grows with client activity, independent of routing. pid 116 grew faster (115 s, launched during busy boot) than its respawns (131-132 s), which slightly favours event-driven growth over a fixed timer.

## Fix, official first

- **Do not** raise or override the audiomxd jetsam limit. It is stock and sheng does not override it.
- **Do not** change the plug-in. It is verbatim sheng and is not the cause.
- **Official step 1:** first check upstream UniXNU-sheng after 639d6a0 for any change to `audio_system_plugins`, the overlay, or audiomxd idle behaviour, and port it verbatim if there is one. If there is none, restore sheng's **documented** condition that the system HAL plug-ins are hidden from audiomxd. Only ShengAudio.driver and the copied BTAudioHALPlugin.driver should be listed: a non-union bind for the 0068 mount, or a per-mount flag that skips the readdir and getattrlistbulk continuation. This also removes the duplicate BTAudioHALPlugin entry. Verify by audiomxd's image count at the kill (expect about 910 instead of 918) or by a non-kill footprint sample.

## Exact next measurement (one batched boot, bounded)

Rows 2 and 3 name the code. Row 1 tells which kind of growth it is. Row 4 separates the device from the overlay.

1. **BootLog growth curve (no hooks).** Every 10 s while audiomxd exists, print:
   - pid, age, `phys_footprint`, tag-2 resident (the existing 0067 walker), thread count;
   - `task_events_info` (messages_sent/received, syscalls_mach/unix, csw, faults), user+system CPU time.

   Linear footprint with high CPU means an internal loop. High message counts mean a client or notification storm. Steps mean an event.
2. **Bounded kernel hook on heap growth: the user backtrace of the code that touches new malloc pages.**
   - In `vm_fault` (zero-fill path), when `proc_name == "audiomxd"` and the map entry's tag is `VM_MEMORY_MALLOC_SMALL` (2), count zero-fill faults per pid.
   - On every 512th fault (8 MB at 16 KB pages, so about 15 samples per instance), print uptime, thread id, footprint, and a 12-frame user frame-pointer walk in `image+offset` form. Reuse the wuji-fault printer, which already resolves `CoreMedia+0x...`.
   - Cap it at 2 instances × 16 samples.
   - Symbolize with `ipsw dyld a2s` against the 24A446 DSC.

   Hook the fault, not `vm_map_enter`: modern malloc reserves large ranges up front (private 477 MB), so region-creation hooks would see only start-up.
3. **Sampled stacks of the busy threads.** At about 60 s and about 100 s of each instance's life, print the user PC/LR plus an 8-frame walk for every audiomxd thread that is runnable or has used more than 50 ms of CPU since the last sample (bounded: at most 75 threads per ThreadLimit, 2 samples).
4. **Bisection in the same image family (separate boots).**
   - (a) As now, but ShengAudio publishes **no device** (empty DeviceList). Device existence versus overlay or bundle.
   - (b) System HAL plug-ins hidden as sheng documents (the fix above). If this alone ends the kills, adopt it.
   - (c) Optional: device present but `IsHidden=1` / `CanBeDefault=0`. Routing versus enumeration.
5. **Free user-space evidence.** ReportMemoryException ran after every kill (pids 422, 445, 465). If Data persisted, pull `ExcResource_audiomxd*` / `JetsamEvent*` .ips from `/private/var/mobile/Library/Logs/CrashReporter`. Then, officially, set `payload.runtime.launchd_job_environment` for `com.apple.audiomxd` with `MallocStackLogging=lite`, which sheng uses for iconservicesagent, so that the next memory-exception report carries allocation stacks.

## Confidence

- **High** that the plug-in, the service, IO, clock, dry mode and the limit are not the cause; that growth crosses a fixed 75 MB limit; and that the side-signal lines are effects.
- **High** that the overlay is additive on wuji (918 = 917 + 1) and so differs from sheng's documented "hidden" state.
- **Medium** that the device's arrival, unadopted as a route and next to all the system drivers, triggers idle churn in VirtualAudio, MediaExperience or CoreMedia.
- **Not determinable statically:** the exact leaking code. Measurements 2 and 3 name it.
