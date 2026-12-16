# b8e: ShengAudio published before audiomxd (design A, plug-in verbatim) — implemented, unbooted, uncommitted

Worktree: ~/code/unixnu/wuji-align. No commits, no boots, no adb. Boot config unchanged: wuji-f=0x42200af (dry),
log-audio=1, lock press at 260 s (dry only).

## Decision: A, with the plug-in left verbatim (B rejected)

Evidence:
- apfs-127: audiomxd[112] ran the plug-in's Initialize at 63.96 s. console-wuji.txt:1302 shows the mlock of the 0xc000 ShengAudio
  __TEXT. ShengAudio was published at 130.08 s. The result was opens=0 / loads=0 / no trace through 367 s, including the
  260.15 s press.
- StartIO already calls connectService() again (hal:570-572). So "no retry" is wrong, and B's "make StartIO reconnect" would
  change nothing. No StartIO came after 130 s.
- apfs-125/126: restarted audiomxds connected at Initialize (loads 1-5, opens 1-5, maps 3 each) and requests stayed 0 through the
  press. Those audiomxds were the bloating ones, so this is confounded. It still means that connecting late is not the whole
  answer, and that what matters is the state at device creation.

Why A:
1. **Official alignment.** Sheng's invariant is that the service exists before audiomxd loads the plug-in. Its firmware comes
   from "modem:" in the kernel, so the service is up before launchd.
   - A restores that invariant.
   - ShengAudioService.cpp, hal/ShengAudioPlugIn.c and ShengAudioAbi.h stay byte-identical to refs/UniXNU-sheng 639d6a0 (cmp
     checked).
   - B adds about 45 lines to sheng's plug-in.
2. **Robust for any later client.**
   - With A, every audiomxd Initialize after ~52 s connects: the first one, and every restart.
   - So the HAL builds the device with the real latency and safety offset (14400/15360, not 960/1920), with setHostClock done
     before any IO, and with the property trace recorded.
   - B connects the first audiomxd only after device creation. Its device is built from the unconnected values, the 24 MHz
     clock risk remains (B's R2), and an early failed StartIO cannot be undone (B's R3).
3. **Safety.** The early path makes no amp, I2C, GPIO, DSP or SMMU call.
   - startOutput is still reached only from serve(), after pathUp, on the audio thread, so the b6 ladder is unchanged.
   - Dry is decided inside startOutput, so dry never touches the amps.
   - A start remembered before serving runs the full ladder, and the ring is memset first, so nothing mixed before serving can
     play.
4. **Cost.**
   - Kernel: +684 B of WujiAudio code and +44 B of LegacyDisplayProbe code, both in __TEXT,__text (which goes to __TEXT_EXEC).
   - __TEXT,__cstring and __TEXT,__const are unchanged, with no __literal sections. __DATA is unchanged (new fields live in the
     run-time State).
   - __DATA_CONST: +160 B and +14 B.
   - No rebuild of the addon or the trust cache: **addon11 stays**, because the plug-in is unchanged.
   - B would need addon12, a new CDHash and the owner-trust append (B's R8).

The one gap A cannot close: if a boot ever gets audiomxd before ~52.8 s, today's StartIO retry still applies. The publish is at
~52.8 s; launchd's dyld finishes at 58.0 s and audiomxd starts at ~61.8 s, so the margin is ~11 s.

## Changes

- **package/WujiAudio.cpp**
  - `State`: new fields `published`, `dead` (volatile) and `threadStarted`, `publishTried`.
  - New `publishEarly()`, placed after `publishService()`. It runs once a boot: setupShared, then `published=1`, then
    publishService. It also checks `native_audio_service[0]==1`, which closes the old gap where a failed attach was reported as
    success.
  - `serviceUp()`: pathUp first; then a fallback publish only if none was tried; then `serving=1` and OutputReady.
  - The serving log line now reports the requests before serving and `want`.
  - `audioThread` is split:
    - `bringUp()` is the old body;
    - the new wrapper sets `dead=1` on every early return and logs `bring-up ended`;
    - `dead=1` is also set when serviceUp returns without serving.
  - `makeState()` is split out of wuji_audio_start.
  - New `extern "C" wuji_audio_publish()`: needs wuji-f 0x4, does nothing in LOOK mode, and touches no hardware.
  - `wuji_audio_start()`: creates `g` if absent and starts the thread once (`threadStarted`). It sets `dead` if the thread cannot
    be created.
  - `sheng_audio_memory`: now gated on `published`.
  - `sheng_audio_request`: now gated on `published`, and records the request first.
    - When `dead`, Start* is refused with -1 (which shows as NotReady, then the HAL's NotRunning). Stop* is always taken.
    - Otherwise a start is remembered: `startGen++`, `want |= Running`, wake.
- **package/WujiAudio.h**: declares `wuji_audio_publish`.
- **package/LegacyDisplayProbe.cpp**: `wujiFeatureThread` now runs `IOSleep(15000)`, then
  `wujiFeatureStep("audio service", wuji_audio_publish)`, then `IOSleep(19500)`.
  - The step name is in __DATA_CONST.
  - ui census, sensors, display, wifi, bt and audio keep their apfs-127 times (76.3 to 103.8 s).
  - The hardware audio step stays last.
- **porting.toml**: one audio finding (the apfs-127 evidence, the b8e choice and why not B). It parses with tomllib, and so does
  board.toml.

## Host checks done

- `cc1.py cpp` with the build's compile_cpp flags (-Wall -Wextra -Werror): WujiAudio.cpp compiles with rc 0.
- LegacyDisplayProbe.cpp compiles with rc 0. It gives the same 13 -Wsign-conversion warnings as the unmodified copy, all in
  existing code.
- Section sizes, old -> new, measured with `size -m` on objects compiled from the pre-b8e copies in scratchpad/b8e-orig:

| Object | Section | Old | New |
|---|---|---|---|
| WujiAudio.o | __TEXT,__text | 22128 | 22812 |
| WujiAudio.o | __DATA_CONST,__const | 2527 | 2687 |
| WujiAudio.o | __DATA,__common, __bss, __const | 560 / 12 / 16 | unchanged |
| LegacyDisplayProbe.o | __TEXT,__text | 12884 | 12928 |
| LegacyDisplayProbe.o | __TEXT,__cstring / __TEXT,__const | 1102 / 44 | unchanged |
| LegacyDisplayProbe.o | __DATA_CONST,__const | 75 | 89 |

- `nm`: WujiAudio.o defines `T _wuji_audio_publish`, and LegacyDisplayProbe.o has `U _wuji_audio_publish`. The new format sits in
  `__DATA_CONST` as `__ZZ18wuji_audio_publishE15wuji_log_format`.
- The official files are byte-identical to ~/code/unixnu/refs/UniXNU-sheng (639d6a0): package/ShengAudioService.cpp,
  hal/ShengAudioPlugIn.c and package/ShengAudioAbi.h.
- Objects are in scratchpad/b8e-obj (`*.old.o` / `*.new.o`).
- Not done: the full kernel build and the segment report. Run the build before booting, and confirm there is no growth of the
  __TEXT hole.

## Expected log (next boot, dry, wuji-f 0x42200af, addon11)

Timeline (apfs-127 times plus the new step). In the Pass column, P is the 52.8 s publish time.

| ~time | Line | Pass |
|---|---|---|
| 36.3 s | `wuji usb: start (wuji-f 0x42200af)` (the feature thread starts here) | |
| 51.3 s | `wuji-f: starting audio service` | |
| 52.8 s | `audio: service published early (1), lead 14400` | **P < audiomxd start** (audiomxd ~61.8 s; its `wuji-amxd: audiomxd[N] #1 r1 ... age A` gives the start time as up − A) and P < `hello, launchd` (~58.3 s) |
| ~64 s | `pid N[audiomxd] wiring executable range from ... (0xc000 long): rejected` | Initialize ran after P |
| 76.3 s / 81.8 s / 87.3 s / 92.8 s / 98.3 s | `wuji-f: starting ui census`, `sensors`, `display survey`, `wifi`, `bluetooth` | unchanged times |
| 103.8 s | `wuji-f: starting audio` | then the same audio: next:... ladder as apfs-127 |
| ~125 s | `audio: SPF ready after ~20000 ms` | |
| ~130 s | `audio: service serving (1, dry) after ~24800 ms, R requests before, want W` | R = StartIO calls that reached the service before serving. W & 1 means a start is still wanted: it is followed by `audio: serve start 1 (dry): battery P%, amplifiers on 0, ladder ~2xx ms, ...: playing` |
| 260.15 s | `audio: lock-sound press: 1` | |
| ~260 s | `audio: serve start k (dry): ... amplifiers on 0 ...: playing`; later `audio: serve stopped (dry, stop): ..., lost 0, late L holes H, ..., lead 14400+` about 5 s after the StopOutput | dry, no amplifier lines |

BootLog rows (any round after ~64 s; final round after 260 s):
- `[audio-service] st=1 opens>=1 closes=0 requests>=1 refused=0 maps>=3 press=1 ...`
  - opens>=1 is already true at ~64 s, before serving.
  - requests>=1 at or after the 260 s press, or earlier if the HAL started IO before serving.
- `[audio-props] loads>=1 vol=1000 ...` comes with the full device-creation trace in `[audio-trace n/N]` (N about 59, as in
  apfs-125/126).
- `[audio-clock] step=0 va!=0 ...` and `[audio-thread] ... clock=19200000/0`: the host clock was set at Initialize (~64 s).
- `[audio-requests] t:0 t:2 ...` (0 StartOutput, 2 StartInput, 1/3 Stop*). Timestamps under ~130000 ms are early starts that were
  remembered, not refused.
- `[audio-serve] dry=1 warm_ms=~200 lost=0 starts>=1 dry_starts=<starts> faults=0 checks>0 maxgap<=60`.
  - review: the column (native_audio_serve[4], dry starts) was labelled `refused=`; renamed `dry_starts=` in BootLog.c:307 (+3 B
    __DATA_CONST). In a dry boot it equals `starts`.
- `[audio-io] writes>0 ahead=~14400.. ...` and `late` small after the press.
- `[amps]` is unchanged from boot. There are no `amplifiers loaded/on` lines.

## How to read the result

| Seen | Meaning / next step |
|---|---|
| `published early` missing or after audiomxd's start | Ordering failed. Check the `wuji-f: starting audio service` time and any `audio: step 80 failed: -12/-2` (setupShared, or attach/start of the service). |
| opens=0 although published before audiomxd | The plug-in cannot open the service: check the NativeSandboxGrantProcess grant, or the bundle (0068/0070, the addon11 trust). Not a timing problem. |
| opens>=1, loads>=1, requests=0 through 600 s | H3: audiomxd never routes to the device or never plays the lock sound. Use `[audio-trace]` (failed selectors in upper case, transport and route properties). B would not have helped either. |
| requests before serving, then `serve start 1 (dry) ... playing` at ~130 s | H1 confirmed. Without "remember" this device would have been lost. |
| `bring-up ended ... starts refused` / `[audio-service] refused>0` | The DSP path failed and `dead` was hit. Look for the failing audio/adsp step. |
| `audio: serve ... lost N>0` | Loud periods were dropped during a ladder. A late-arriving lock sound is expected to lose ~200 ms at most. Investigate if every run loses periods. |

## Follow-ups (one per boot, not in this batch)
1. Run the audio hardware step first among the hardware steps.
2. Trim the `next:` pauses on stretches that are proven over 3 or more boots.
3. Long term, the official route: sheng's in-kernel "modem:" ADSP firmware source, so that serving itself comes before launchd.
