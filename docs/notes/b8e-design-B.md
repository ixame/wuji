# b8e Design B: the plug-in connects late, without a boot-order change

Worktree: ~/code/unixnu/wuji-align (batch 8, not committed). Only file changed: hal/ShengAudioPlugIn.c, which is a userland
plug-in. Kernel __TEXT, __DATA and BootLog.c stay as they are. Evidence comes from captures apfs-125, apfs-126 and apfs-127.

## 0. What the evidence says first

1. **The "lazy StartIO connect" already exists, unchanged from sheng.** In hal/ShengAudioPlugIn.c:570-572, StartIO calls
   `connectService()` when `gIoUsers == 0`. `connectService()` returns at once if gControl is already set, and otherwise opens the
   service. The comment at line 131 says so: "a failure here is retried at the first StartIO". So "the plug-in only connects in
   Initialize and never retries" is wrong for StartIO. Design B as briefed ("make StartIO call connectService") would change nothing.
2. **apfs-127: the plug-in loaded, and no StartIO came after the service was published.**
   - console-wuji.txt:1302 `[63.958] pid 112[audiomxd] wiring executable range 0x102ca0000-0x102cac000: rejected` is the `mlock` in
     `keepImageResident()`, the first statement of Initialize (line 158). So Initialize ran at about 64 s. The service did not exist
     yet (it was published at 130.082 s), so `[audio-props] loads=0`.
   - `[audio-service] opens=0 maps=0` until the end of the capture (about 367 s), including the lock press at 260.15 s (`press=1`).
     If StartIO had run after 130 s, its `connectService()` would have opened the service: `ShengAudioUserClient::start` would make
     opens=1. So audiomxd did not call StartIO after 130 s at all. Whether it called StartIO between 64 s and 130 s (and got
     `kAudioHardwareNotRunningError`) cannot be seen: before a connect, trace() and the diag do nothing (`if (!gControl) return`).
3. **apfs-125 and apfs-126: connected, and still requests=0.** In those boots an audiomxd restarted after the service existed, so
   Initialize connected (`loads=1..3`, `opens=1..4`, a full 59-entry `[audio-trace]`). In apfs-125 the connected audiomxd[372] was
   alive at the 260 s press (`opens=1 closes=0 press=1`), and still `requests=0`. That audiomxd was the bloating one (killed at
   310 s with 75 MB), so this evidence is confounded but suggestive: **a connection alone does not make audiomxd start IO for the lock
   sound.** Design B closes the connect gap and gives visibility. It is probably not, by itself, the fix for requests=0.
4. **Upstream and other devices.** refs/UniXNU-sheng (639d6a0), refs/pr-sheng183 and refs/UniXNU-aston carry the same plug-in.
   Aston differs only by `keepImageResident` and the macOS `#if`. Neither handles a late service. Sheng avoids the problem by
   ordering: LegacyDisplayProbe.cpp:637 calls `sheng_audio_probe()` early, so the DSP and service are up before launchd starts
   audiomxd. UniXNU main has no audio plug-in. The device records (dby-w09, evb10, oneplus13t) use other plug-ins and say nothing
   about late services. Nobody upstream has solved this. The correct AudioServerPlugIn way is documented in the SDK header
   (iPhoneOS27.2.sdk AudioServerPlugIn.h:545-560): a change to latency or safety offset must go through
   `RequestDeviceConfigurationChange`.

## 1. Which properties depend on the connection (HAL caching)

| Property | Before connect | After connect | Cached by the HAL at device creation (~64 s)? | Action |
|---|---|---|---|---|
| Latency `ltnc` (line 329) | `2*480 = 960` | `lead_frames` = 14400 at publish (WujiAudio.cpp:897 kLeadFrames = 30 periods; raised only by syncPlayback during playback) | yes (trace shows `ltnc2og/ltnc2ig` read once at creation) | **fallback becomes 14400** (same as what sheng's HAL reads at load) |
| Safety offset `saft` (line 332) | 960+960 = 1920 | 14400+960 = 15360 | yes | follows the latency |
| Stream formats, rates, zero-timestamp period, clock domain | constants | constants | yes | none (never stale) |
| IsAlive (line 325) | 1 | 1 | — | **keep 1**. VirtualAudio builds its Thunderbolt driver device and ports from the device it finds at load (sheng i525-i529). IsAlive=0 marks a device as gone, and 0→1 is not a documented transition. |
| IsRunning (line 326) | `gIoUsers>0` (0, since StartIO fails) | same | no (it is notified) | none |
| GetZeroTimeStamp / DoIOOperation | NotRunning / no-op | real | — | none (only reachable after StartIO succeeds) |
| AudioGetHostClockFrequency constant (setHostClock) | 24 MHz until connect | 19.2 MHz | **unknown**: HAL objects made at 64 s may have read 24 MHz | residual risk R2, measured by `[audio-io] int=` |

With a 960/1920 latency and safety offset cached, the audio server would write only about 1920 frames ahead. The service takes each
period 14400 frames ahead, so every period would be taken before it was written (the sheng i537 failure mode). That makes the
fallback change necessary, not cosmetic.

## 2. The design (hal/ShengAudioPlugIn.c only)

### 2a. The not-connected latency matches the service's initial lead (line 124)
```c
// Before the service is mapped the device answers the lead the service starts with (kLeadFrames, 30 periods, AudioProbe.cpp /
// WujiAudio.cpp): the audio server reads latency and safety offset once, when it creates the device (wuji: ~64 s, the service ~130 s).
static const UInt32 kStartLead = 30 * SHENG_AUDIO_PERIOD_FRAMES;
static UInt32 latencyFrames(void) {return gControl ? gControl->lead_frames : kStartLead;}
```
ShengAudioAbi.h stays verbatim, so the constant lives in the plug-in. WujiAudio.cpp:167 gets a comment pointing at it.

### 2b. A diag/trace stand-in before the connect (lines 165-169, 186-193, 218-222, 436-441)
```c
static uint8_t gEarly[4096] __attribute__((aligned(16)));   // diag + trace until the control page is mapped
static uint8_t *page(void) {ShengAudioControl *c = __atomic_load_n(&gControl, __ATOMIC_ACQUIRE); return c ? (uint8_t *)c : gEarly;}
```
- `trace()`: drop `if (!gControl) return;` and use `page() + SHENG_AUDIO_TRACE_OFFSET`.
- `GetPropertyData` unknown-property diag (436), `setProperty` volume (218) and `Initialize` (165): use `page()` in place of
  `gControl` and do it unconditionally. `loads` then counts every load.
- `noteCall` and `hookThrow` (arm64 only, not built for arm64e) stay as they are.

### 2c. Adopt the early record and mark the connect (in `connectService`, after the magic check at line 68, before `gControl = c`)
```c
static UInt32 gTries, gEarlyStarts, gEarlyStartSec;
static UInt32 upSec(void) {mach_timebase_info_data_t tb; mach_timebase_info(&tb); return (UInt32)(mach_absolute_time() * tb.numer / tb.denom / 1000000000ull);}
static void traceInto(uint8_t *p, UInt32 sel, UInt32 info);   // trace()'s dedup body, on page p
static void adoptEarly(ShengAudioControl *c) {
    uint8_t *p = (uint8_t *)c;
    ShengAudioDiag *d = (void *)(p + SHENG_AUDIO_DIAG_OFFSET), *e = (void *)(gEarly + SHENG_AUDIO_DIAG_OFFSET);
    const ShengAudioTrace *t = (const void *)(gEarly + SHENG_AUDIO_TRACE_OFFSET);
    d->loads += e->loads; e->loads = 0;
    for (UInt32 i = 0; i < e->count && d->count < SHENG_AUDIO_DIAG_SLOTS; ++i) {d->selector[d->count] = e->selector[i]; d->where[d->count] = e->where[i]; d->count++;}
    if (e->volume_sets) {d->volume_milli = e->volume_milli; d->volume_sets += e->volume_sets;}
    for (UInt32 i = 0; i < t->count && i < SHENG_AUDIO_TRACE_SLOTS; ++i) traceInto(p, t->entry[i][0], t->entry[i][1]);
    // Markers, printed by BootLog's existing [audio-trace] row as <fourcc><object><scope><kind>:
    if (gTries > 1) traceInto(p, 'late', (upSec() / 2 > 255 ? 255 : upSec() / 2) << 24 | 'p' << 16);           // "late65pg": at ~130 s
    if (gEarlyStarts) traceInto(p, 'goIO', (gEarlyStarts > 255 ? 255 : gEarlyStarts) << 24 | 'p' << 16 | 2);   // "goIO3pG"
    if (gEarlyStarts) traceInto(p, 'goT0', (gEarlyStartSec / 2 > 255 ? 255 : gEarlyStartSec / 2) << 24 | 'p' << 16);
}
```
`connectService` returns **-1 when the service is absent** (`IOServiceGetMatchingService` returns 0) and **-2 when it is present but the
open, map or magic check failed**. StartIO still treats any nonzero result as failure (line 571 unchanged). StartIO's failure branch
adds `if (!gControl && !gEarlyStarts++) gEarlyStartSec = upSec();`.

### 2d. The watcher: started once from Initialize when the connect fails (after line 163)
```c
// The service can come up after the audio server loaded this plug-in (wuji: audiomxd ~61 s, ADSP, SPF and graphs ready ~130 s). Until it
// appears, connect every 500 ms for at most 10 minutes. The watcher only maps the memory and sets the host clock; it never starts or stops
// a direction (that stays with StartIO and StopIO), so the service and the amplifiers see nothing new.
static void *awaitService(void *unused) {
    (void)unused;
    for (unsigned i = 0; i < 1200; ++i) {
        usleep(500000);
        pthread_mutex_lock(&gLock);
        const int r = connectService();        // 0 also when StartIO connected first
        pthread_mutex_unlock(&gLock);
        if (r == 0) {
            os_log_error(OS_LOG_DEFAULT, "ShengAudio: service connected late");
            if (latencyFrames() != kStartLead && gHost)        // the HAL cached kStartLead: ask it to read latency and offset again
                gHost->RequestDeviceConfigurationChange(gHost, kDevice, 0, NULL);   // outside gLock (the host may call StopIO)
            return NULL;
        }
        if (r == -2) return NULL;               // present but refused: no open and close every 500 ms
    }
    return NULL;
}
// in Initialize, after the os_log at line 164:
if (connected) {pthread_t t; pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
                if (pthread_create(&t, &a, awaitService, NULL)) {} pthread_attr_destroy(&a);}
```
`PerformDeviceConfigurationChange` (line 176) already returns 0, so the HAL re-reads latency and safety offset. On wuji's first connect
`lead_frames` is still 14400 (syncPlayback raises it only during playback), so this request is a guard that should never fire. If it
ever does, it is the documented way to change latency.

`gControl` is stored with `__atomic_store_n(..., __ATOMIC_RELEASE)` (line 69), because property threads now read it through `page()`
without the lock.

### 2e. Things this design deliberately does not do
- **No connect on the property path.** Property calls come from HAL threads that may hold HAL locks. A connect there would do an
  IOServiceOpen, three maps and the host-clock IOConnectCall inside them, and the latency answer would change in the middle of a
  device query. The 500 ms watcher connects within half a second of publication anyway.
- **No IOServiceAddMatchingNotification.** It would be the textbook IOKit way, with no polling. But it needs an IOKit notification
  port inside audiomxd's sandbox, which no boot has exercised, and a denial would fail silently. Polling uses only
  `IOServiceGetMatchingService` and `IOServiceOpen`, which the same process already used successfully (apfs-125/126: opens=1..4).
- **No hiding of the device until the connect** (empty DeviceList, then `PropertiesChanged(kPlugIn, 'dev#')`). That is the hot-plug
  model, and it avoids stale caches completely. But it changes how VirtualAudio first meets the device (Thunderbolt driver device and
  ports, i525-i529). Keep it as variant B' if R2 or R3 below are confirmed.
- **No faked StartIO before the connect** (reporting success, discarding samples). A failure is the honest answer. 2c records it.

### 2f. Divergence from sheng 639d6a0
About 45 lines in one file: 2a (one constant), 2b (`page()` and 4 call sites), 2c (adopt and markers, return codes), 2d (watcher).
**When the service exists before audiomxd** (sheng's order, and every audiomxd restart on wuji), Initialize connects, the watcher never
starts, gEarly holds only zeros, and the latency answer is lead_frames as before. **Behaviour is then identical to sheng.** That is
the argument for keeping ours and offering it upstream (no push from here). Sheng also never notifies the HAL when syncPlayback raises
lead_frames mid-boot. That is pre-existing upstream behaviour and is left alone.

## 3. Risks
- **R1. Most likely: requests stay 0.** apfs-125 had a connected plug-in at the press and requests=0 (confounded by that audiomxd's
  bloat). If audiomxd never starts IO for the lock sound (no route or default device, the lock not taken, system sounds), B only makes
  this visible. It does not fix it.
- **R2. The host-clock constant is set at ~130 s, not before device creation.** HAL objects made at 64 s may have cached 24 MHz.
  StartIO sets it again (line 574), but a cached value would bring back the i546 stutter: IO cycles 25 % long.
  Measure with `[audio-io] int=`. Fix with option A (service first) or B'.
- **R3. An early StartIO failure (64-130 s) may make VirtualAudio or the client give up on the device for the session.** B cannot
  prevent it, only show it (`goIO`). Fix with option A.
- **R4. kStartLead duplicates WujiAudio.cpp kLeadFrames.** If one changes without the other, the stale-latency problem returns. The
  guard in 2d recovers it through RequestDeviceConfigurationChange, but only if the HAL honours that request with no IO running.
- **R5. A plug-in thread inside audiomxd.** At most 1200 mach calls over 10 minutes when the service never comes, for example with
  the audio feature off; one 512 KB stack. Footprint grows by about 388 KB of iokit_mapped after the connect (the rings, as in
  apfs-125's ledger). That is expected, not a leak.
- **R6. A race between the watcher and StartIO.** Both connect under gLock, and `connectService` is idempotent. A trace entry
  written lock-free during adoptEarly can be lost, which affects diagnostics only.
- **R7. Speaker safety is unchanged.** The watcher issues only SetHostClock (selector 4). Start and Stop come only from
  StartIO/StopIO (unchanged), and WujiAudio's dry ladder never calls the amplifiers. The -2 stop prevents a loop of IOServiceClose
  → clientClose → Stop* requests.
- **R8. The CDHash changes.** stage-audio-runtime.py must re-append the trust entry. If it does not, the plug-in is refused, and the
  `wiring executable range` line for audiomxd at ~64 s is missing (a cheap check).

## 4. How one boot verifies it (same wuji-f as apfs-127: dry, lock press at 260 s; no tone bit)
Expected, in order:
1. ~64 s: `pid N[audiomxd] wiring executable range ... rejected`. The plug-in loaded and Initialize ran.
2. ~130 s: `audio: service published (1, dry)`. Within 0.5 s: `[audio-service] opens=1 maps=3 closes=0`, `[audio-props] loads=1
   vol=1000`, `[audio-thread] ... clock=19200000/0`.
3. `[audio-trace 0/N]` holds the device-creation sequence from ~64 s (`cust1gg dev#1gg clas2gg ... ltnc2og saft2og ...`, the same
   59 entries as apfs-125/126), then `late65pg` (connected at about 130 s). It shows `goIO<n>pG goT0<s/2>pg` only if StartIO was
   tried before the connect.
4. After the 260 s press, the decision table:

| Observation | Meaning | Next step |
|---|---|---|
| opens=0 | plug-in refused (no `wiring` line), watcher not started, or the open was denied | check trust and NativeSandboxGrantProcess |
| opens=1, requests=0, no `goIO` | audiomxd never asked for IO: **B works, and requests=0 is a routing or lock-sound problem** (R1) | look at SpringBoard's lock and system sound, and the default device (`dflt`/`sflt` in the trace) |
| opens=1, requests=0, `goIO`>0 | an early failed start poisoned the session (R3) | option A: publish before audiomxd |
| requests≥2, `[audio-serve]` dry start, `[audio-io] writes>0` | IO flows | check `ahead_min` ≳ 14000 (the HAL used the 15360 safety offset), `late`/`holes` ≈ 0, `int=` mostly in the 15-25 ms bucket (if it is mostly in 25-40, R2: 24 MHz was cached) |

5. audiomxd health is unchanged. The `wuji-amxd` footprint stays flat (about 9 MB plus about 0.4 MB iokit_mapped after 130 s), with
   no jetsam kills.

## 5. Verdict
B is cheap, carries no kernel cost, behaves identically to sheng when the service comes first, and is upstreamable. It is the right
minimal correction for a late service. Most of its value is that **one boot tells whether the remaining requests=0 is ours (R2/R3,
which need option A) or audiomxd's.** It should not be expected to make the lock sound play by itself (R1).
