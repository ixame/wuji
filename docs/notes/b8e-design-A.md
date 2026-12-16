# b8e design A: publish ShengAudio before the audio server loads its plug-in

Worktree: ~/code/unixnu/wuji-align (uncommitted batch 8). Evidence: ~/code/unixnu/captures/apfs-127-stale-1.
Official reference: ~/code/unixnu/refs/UniXNU-sheng (639d6a0).

## 0. What the evidence says (and one correction to the brief)

1. **The plug-in loaded and ran Initialize at 63.96 s.** console-wuji.txt:1302 reads
   `pid 112[audiomxd] wiring executable range from 0x102ca0000 to 0x102cac000: rejected`. That is the mlock call in the plug-in's
   `keepImageResident()`, the first thing Initialize does (hal/ShengAudioPlugIn.c:139-160). The range is 0xc000 bytes, which is
   exactly the `__TEXT` vmsize of the built ShengAudio.driver/ShengAudio (`otool -l`). The service was published at 130.08 s, so
   `connectService()` in Initialize found nothing.
2. **Correction: the plug-in does retry.** StartIO calls `connectService()` again whenever `gIoUsers == 0` and it is not connected
   yet (hal/ShengAudioPlugIn.c:565-586; the comment at :131 says "a failure here is retried at the first StartIO"). So a StartIO
   after 130 s would have connected, and `opens` would read 1. The trace shows `opens=0 maps=0 requests=0` at every round up to
   600 s, even after the lock press at 260 s (`press=1`, console.txt:88). So **the HAL never called StartIO after 130 s at all.**
   The late publish is a fact. It is not proven to be the reason nothing played. Some possibilities stay open:
   - (H1) an early StartIO (64-130 s) failed with kAudioHardwareNotRunningError, and audiomxd's routing layer gave up on the device;
   - (H2) the HAL built the device with the fallback values the unconnected plug-in returns: latency 960, safety offset 1920
     (`latencyFrames()` with `gControl == NULL`, :124/:329/:332). Sheng's real values are 14400 and 15360. It is not known
     whether audiomxd re-reads them;
   - (H3) the device was never routed or selected, or the lock sound was not played, for reasons unrelated to timing.

   While unconnected, the plug-in records nothing. `trace()` and the diag page need `gControl` (:186-193), so apfs-127 has no
   `[audio-trace]` rows, `[audio-props] loads=0` and `[audio-clock] step=0`. We have no view at all of what audiomxd did.
3. **Sheng's order.** Sheng publishes only after the DSP is ready (AudioProbe.cpp:1083-1112: `publishService()`, then
   `OutputReady` and `serving=1`). But sheng reads the ADSP firmware in the kernel from the modem partition (`"modem:"`,
   AdspProbe.cpp:505, AdspFirmware.c). Its DSP, and so its publish, can therefore come before launchd. The plug-in's design
   assumption ("Connects at once, so the service sees the audio server load the plug-in") holds on sheng. It does not hold on
   wuji, whose firmware only exists once the addon is mounted (`wuji_audio_files_ready` waits for `native_gpu_addon_stage >= 1`,
   which happens at launchd exec, about 58 s).
4. **Why serving comes so late on wuji** (apfs-127):
   - feature thread: 40 s sleep, then 5 steps of 5.5 s, so audio starts at 103.8 s;
   - about 14 `next:` pauses of 1.2 s (about 17 s) out of the 24.8 s of bring-up;
   - firmware copy of about 5 s (119.8 to 124.5 s).

   Even at its best (thread at the late probe, no pauses), SPF can only be ready about 8-10 s after the addon mount: about 66-70 s.
   That is still after audiomxd's Initialize at about 64 s. **Moving `wuji_audio_start` earlier cannot beat audiomxd by
   itself**; the only official way to do that is sheng's in-kernel firmware source. So publish-before-ready is needed on wuji in
   every variant.

## 1. Design: early publish, "remember" semantics

Principle: **only the state the plug-in needs at Initialize moves early. The DSP, the amplifiers and the serve loop stay exactly
as in batch 8.** ShengAudioService.cpp and hal/ShengAudioPlugIn.c stay verbatim (official). Every change is in wuji's own
WujiAudio.cpp and in one call site.

### 1.1 Two flags instead of one

`serving` is split into **published** and **serving**:
- **published** (memory maps allowed, requests recorded and remembered): set just before `publishService()` at about 52 s.
- **serving** (the DSP path is up and the serve loop is running): set where it is set today, in `serviceUp()` after `pathUp()`.
- **dead**: the bring-up failed. From then on, start requests are refused.

### 1.2 What the plug-in sees at Initialize (about 64 s)

`connectService()` succeeds:
- IOServiceOpen, so `opens=1`;
- 3 maps, so `maps=3`;
- magic and version are valid (`setupShared` writes the magic last, with release ordering);
- `ticks_per_frame_q32` is computed with 128-bit math (19.2 MHz timer: 400 ticks per frame);
- `out_anchor_host` is anchored at about 52 s, and that one timeline holds for the boot, as the ABI says;
- `lead_frames` is 14400 (kLeadFrames).

It then calls `setHostClock()`, so the 24 MHz constant is rewritten on the shared page at Initialize, as on sheng. Diag `loads=1`
is recorded, and the property trace starts recording. So the HAL creates the device with **sheng's real latency and safety
offset (14400 / 15360)**, not the fallback values (960 / 1920). That removes H2.

**lead_frames / latency stay valid:**
- The value read at connect is the same 14400 that sheng publishes at its own connect.
- The plug-in reads `lead_frames` live on every property query.
- `syncPlayback()` raises it after the first run (WujiAudio.cpp:916-925) without notifying the HAL, exactly as sheng does
  (AudioProbe.cpp:519-525).
- The anchor at about 52 s only makes frame numbers larger (about 4.5 M frames at 145 s). `framesNow()` uses 128-bit math, and
  the plug-in's Float64 sample times are exact below 2^53.

### 1.3 StartOutput before the path is ready: remember, don't refuse

Today, with the verbatim service, a request while not serving returns -1. ShengAudioService turns that into kIOReturnNotReady,
and the plug-in's StartIO returns kAudioHardwareNotRunningError with `gIoUsers` unchanged (hal:575). The plug-in would try again
on the next StartIO. But the HAL does not retry by itself: the client's start fails, and whether audiomxd's route layer ever
starts that device again is exactly the unknown H1. Refusing early would recreate today's failure, just later in the chain.

Proposed behaviour while published but not serving: **accept**.
1. Record the request in `native_audio_requests` (ms << 4 | selector).
2. Update `want` and `startGen`, then wake the thread.
3. Return 0.

The HAL then runs IO: GetZeroTimeStamp works because the anchor is valid, and DoIOOperation mixes into the ring. Nothing is
consumed yet.

When `serviceUp()` sets serving, `serve()` sees `want & OutputRunning` and `startGen != failedGen` and calls `startOutput()`.
`startOutput()` runs the full ladder (zeros proven, ON, 60 ms of zeros, 8 slots, UNMUTE; dry: the same timing with no amplifier
calls), and it memsets the whole ring first (WujiAudio.cpp:1103). So nothing mixed before serving can play, and no stale burst is
possible.

A StopOutput before serving clears `want`, so the serve loop starts nothing.

Sheng has no official behaviour for this case: its publish-to-serving window is a few instructions long. So this departs from
nothing that has been tested. It is also the only choice under which a HAL that starts IO once and keeps it running is served
when the DSP arrives.

**dead:** if the bring-up fails, the device must not lie forever. When the audio thread gives up (any early return, or
`serviceUp()` returning), `g->dead = 1`. From then on, start requests are recorded and refused (-1, so NotReady and an honest
HAL error). Stop requests are always accepted.

### 1.4 Concrete changes (file, function, current line)

**package/WujiAudio.cpp**
- `struct State` (:216-228): next to `volatile uint32_t want, serving, startGen;` add `volatile uint32_t published, dead;` and
  `bool threadStarted, publishTried;`. All of this is run-time state (IOMallocZero), so nothing is added to `__DATA`.
- New `bool publishEarly()` (place it after `publishService()`, :1190-1197):
  ```cpp
  bool publishEarly() {
      g->publishTried = true;                                   // the classes are registered once, never twice
      if (!g->ctl && !setupShared()) {afail(AuServing, -12); return false;}
      __atomic_store_n(&g->published, 1u, __ATOMIC_RELEASE);   // before the publish: the plug-in may map at once
      if (!publishService() || native_audio_service[0] != 1) {
          __atomic_store_n(&g->published, 0u, __ATOMIC_RELEASE);
          afail(AuServing, -2);
          return false;
      }
      return true;
  }
  ```
  Checking `native_audio_service[0] != 1` closes a gap that exists today. `sheng_audio_service_start()` reports an attach or
  start failure only through `[0] = -1/-2`, but `publishService()` returns true anyway.
- `serviceUp()` (:1210-1227): keep `pathUp()` first. Replace `setupShared()`, `serving=1` and `publishService()` with:
  ```cpp
  if (!g->published && (g->publishTried || !publishEarly())) {WUJI_LOG("audio: service not published\n"); return;}
  __atomic_store_n(&g->serving, 1u, __ATOMIC_RELEASE);
  __atomic_or_fetch(&g->ctl->state, ShengAudioOutputReady, __ATOMIC_ACQ_REL);
  ```
  The existing log line becomes `"audio: service serving (%d, %s) after %d ms, %d requests before\n"`, with
  `native_audio_service[3]` as the "requests before" count. No new counter is needed. The rest (astage, the lock-sound thread,
  `serve()`) is unchanged.
- `audioThread` (:1251-1315): rename its body to `bringUp()`. Add `__atomic_store_n(&g->dead, 1u, __ATOMIC_RELEASE);` right after
  `serviceUp();` (:1304, before the keep-alive loop). The new `audioThread` calls `bringUp()` and then sets `dead`, which covers
  every early `return`.
- Split `wuji_audio_start` (:1325-1339) in two:
  - `State *makeState(uint32_t flags)`: the IOMallocZero and the field initialisation moved from `wuji_audio_start`;
  - new `extern "C" void wuji_audio_publish(void)`: needs the wuji-f bit 0x4 and **not** LOOK 0x40000 (look mode never serves),
    and `!g`. It calls `makeState`, then `publishEarly()`, then
    `WUJI_LOG("audio: service published early (%d): %s\n", native_audio_service[0], ok ? kAccepted : kRefused)`.
    It touches no hardware: allocations, the OSMetaClass registration and `registerService` only.
  - `wuji_audio_start`: the guard `|| g) return;` becomes "create g if absent; return if `g->threadStarted`; else start the
    thread".
- `sheng_audio_memory` (:1346-1352): gate on `published` instead of `serving`.
- `sheng_audio_request` (:1356-1373): gate on `published`. Record the slot before anything else (so early and refused requests
  are both visible). If `dead`, refuse start selectors (`return -1`). Otherwise the existing switch and wake run.
- `sheng_audio_diag`: unchanged (it already keys on `g->ctl`).

**package/WujiAudio.h** (:37-40): declare `void wuji_audio_publish(void);` and document "no hardware; about 52 s".

**package/LegacyDisplayProbe.cpp**
- :540: add `extern "C" void wuji_audio_publish(void);` next to the `wuji_audio_start` declaration.
- `wujiFeatureThread` (:552-568): keep the one-at-a-time, named-first rule. Replace `IOSleep(40000);` with:
  ```cpp
  static const char kAudioService[] __attribute__((section("__DATA_CONST,__const"))) = "audio service";
  IOSleep(15000);                                   // ~51 s: console live (40 s); launchd ~58 s; audiomxd Initialize ~64 s
  wujiFeatureStep(kAudioService, wuji_audio_publish);   // publish at ~52.5 s
  IOSleep(40000 - 15000 - 5500);                     // the other steps keep their apfs-127 times
  ```
  The hardware step `wujiFeatureStep(kAudio, wuji_audio_start)` stays last (:566). Do not publish directly in
  `native_legacy_display_late_probe` at 36 s: KeyStore and HidInput do the same preModLoad there, but the comment at :545-547 is
  explicit that a hang before 40 s is not named.

**Untouched:**
- ShengAudioService.cpp and hal/ShengAudioPlugIn.c (verbatim 639d6a0);
- ShengAudioAbi.h;
- BootLog.c: `[audio-service]`, `[audio-requests]`, `[audio-trace]`, `[audio-props]` and `[audio-clock]` all appear as soon as
  `g->ctl` exists;
- patches 0068/0069/0070;
- board.toml: no new boot-arg. The line is at 991 of 1000 bytes, and all of audio's wuji-f sub-bits (<<8, <<16, <<24) are taken,
  so the new behaviour is the default under 0x4 without LOOK.

**Kernel size:**
- 1 WUJI_LOG format changed, 2 new ones and 1 step name, all in `__DATA_CONST`;
- about 300-400 bytes of `__TEXT`;
- 0 bytes of `__DATA`, because the new fields live in State.

Check this with the build script's segment report before booting.

### 1.5 Speaker safety (batch 6 rules) and dry mode

- Early publish and early accepted requests make no amplifier, I2C, GPIO or DSP call. `startOutput()` is only ever reached from
  `serve()`, after `pathUp()`, on the audio thread. That is the same single entry as today. So "no unmute before zeros
  confirmed", "status every 50 ms (≤ 100)" and "DOWN before graph STOP" are unchanged, with the same code path.
- Dry (no 0x400): `g->dry` is computed inside `startOutput()` as before, so the amplifiers are never touched.
- A start remembered from before serving gets the full ladder and a zeroed ring. The first audible frame is whatever the HAL mixes
  for "now plus lead" after UNMUTE.
- `wuji_audio_quiesce` with `g` present but `rst[]` not yet mapped skips both pins (va NULL). It sets `quiesced`, so a later
  start runs dry. That is correct.
- The doorbell hook is live earlier, but it only sets a bit and wakes the thread.

## 2. Moving wuji_audio_start earlier / onto its own thread

- It already runs on its own thread: `wuji_audio_start` only spawns `audioThread` and returns. The latency comes from the feature
  thread's schedule (start at 103.8 s), the addon dependency (≥ about 58 s), the `next:` pauses (about 17 s) and the firmware
  copy (about 5 s).
- Best case with the thread started at the publish step (about 52 s): it waits for the addon on its own, then about 22 s of
  bring-up with pauses, so serving at about 80 s; about 68 s without pauses. Both are still after audiomxd's Initialize (about
  64 s). **Early publish is required either way.** Starting earlier only shrinks the remembered-request window.
- Not in this batch: only 2 captured boots (apfs-124, apfs-127) have run the full DSP bring-up. Running it concurrently with the
  ui/sensors/dpu/wifi/bt steps gives up the hang attribution that apfs-103/105/106 taught. WujiSensors also needs the ADSP, and
  wifi and bt vote RPMh and use SCM.
- Suggested follow-up once design A has proven itself on one boot (in this order; each one is measurable):
  1. run the audio step first among the hardware steps (saves 27.5 s);
  2. cut `kNextPauseMs`/`AD_NEXT_PAUSE_MS` on stretches that have passed on 3 or more boots;
  3. the official long-term route: sheng's in-kernel `"modem:"` firmware source (AdspFirmware.c), which would let the DSP come up
     before launchd as on sheng.

## 3. Risks

1. **The HAL is told IO started while nothing plays (up to about 80 s).** The sound is lost, as it is today. HAL state stays
   healthy, and if the DSP never comes up, `dead` makes later starts fail honestly. The remaining risk is a start accepted before
   `dead`, which stays "running" in the HAL while nothing is heard. This costs only CPU: one IO cycle every 21 ms.
2. **The plug-in mixes into the unconsumed ring for up to about 30 s.** Samples saturate in the ring and the diag counters
   (overlaps, gaps) are inflated before serving. The memset in `startOutput()` makes this unplayable. Read the `[audio-io]`
   numbers with that in mind.
3. **The early setHostClock changes `AudioGetHostClockFrequency` on the shared page for every process from about 64 s instead of
   at the first StartIO.** This is the order sheng runs in. If a process cached 24 MHz before that, it does so on sheng too.
4. **The publish at about 52.5 s must come before audiomxd.** apfs-127: launchd 58.3 s, Initialize 63.96 s, so about 11 s of
   margin. If a boot is faster, the behaviour degrades to today's (the StartIO retry connects later). The verification below
   detects that.
5. **The registration happens about 80 s earlier.** It is still the same preModLoad/postModLoad on g_kernel_kmod_info and the same
   attach to the platform. `publishTried` keeps it to once a boot, because a second static_init would register the metaclasses
   twice.
6. **Early accept is a wuji-only semantic.** It lives entirely in WujiAudio.cpp's request gate. The official files are unchanged.
   If sheng later defines a behaviour for this, our gate is the single place to align.
7. **This may not produce sound by itself.** If H3 is the cause, nothing changes except that the next boot finally shows why: the
   property trace, the request timestamps and `loads`.

## 4. How one boot verifies it (dry, wuji-f 0x42200af, lock press at 260 s)

Expected, in order:

| What | Where | Pass |
|---|---|---|
| publish step | console `wuji-f: starting audio service` about 51 s, `audio: service published early (1): accepted` about 52.5 s | before launchd's boot-args line (about 58 s) |
| Initialize connected | `wiring executable range ... 0xc000` line (about 64 s); `[audio-props] loads=1`; `[audio-service] opens=1 maps=3` | opens ≥ 1 while `requests` may still be 0 |
| host clock at Initialize | `[audio-clock] step=0 va≠0`, `[audio-thread] clock=19200000/0` | set before any StartIO |
| HAL's view | `[audio-trace n/N]` rows (N > 0): every property audiomxd touched; upper-case = failed | latency/safety offset read with the real values; note any failed selector (H3 lead) |
| early requests | `[audio-requests]` entries with ms < the `audio: service serving ... N requests before` timestamp | `refused=0` for them |
| serving | `audio: service serving (1, dry) after ~25000 ms, N requests before` (about 130 s) | if N > 0 and want is still set: `serve start 1 (dry) ... playing` right after |
| lock sound | `audio: lock-sound press: 1` at 260 s, then `[audio-requests]` StartOutput (selector 0) at about 260 s and `serve start k (dry) ... playing`, stop about 5 s after StopOutput | `[audio-io] writes>0`, `ahead_min ≥ lead` (about 14400), `late` small |
| amplifiers untouched | no `amplifiers loaded/on` lines; `[amps]` unchanged from boot | dry rule |

How to read the outcome:
- `opens=0` even with the early publish: the plug-in cannot open the service. Check the `NativeSandboxGrantProcess` grant
  (IOUserClient.cpp in wuji's xnu) and the bundle (0068/0070). Not a timing problem.
- `opens=1`, `requests=0` through 600 s: the HAL never starts IO (H3). Use `[audio-trace]` (failed properties, transport and
  route-related selectors) and confirm the press locked the screen.
- Early StartOutput present and served at 130 s: H1 confirmed and fixed by "remember".
- `refused>0`: `dead` was hit. Look for the audio thread's failing step.

Host checks before any boot (no device):
- build;
- the segment sizes of `__TEXT`/`__DATA` do not grow beyond the code estimate;
- `nm` shows `_wuji_audio_publish`;
- the new strings sit in `__DATA_CONST` (`otool -s __DATA_CONST __const | strings | grep "audio service"`);
- `git diff` shows ShengAudioService.cpp and hal/ShengAudioPlugIn.c unchanged against ~/code/unixnu/refs/UniXNU-sheng.
