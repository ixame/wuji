# b8 kernel + build side: the official audio service (dry first)

Worktree ~/code/unixnu/wuji-align (align/official 116f4cb), uncommitted. Originals: scratchpad/b8-orig/.
Full diff: scratchpad/b8-kernel.diff (+ the three new files below).

## Files
- package/ShengAudioService.cpp: UniXNU-sheng 639d6a0 verbatim (cmp equal). package/ShengAudioAbi.h was already byte-identical.
- patches/xnu-12377/0068-sheng-audio-addon-mount.patch: zzyd's content verbatim, context regenerated after 0062 (inserted after
  "wifi: service executable mount" printf), offset 0xa00, addon4_* variables. `git apply --check` OK on a copy of the applied tree
  (xnu-work: 0062..0067 verified applied by reverse-check), and 0068 + 0069 apply in sequence.
- patches/xnu-12377/0069-wuji-audio-quiesce.patch: weak wuji_audio_quiesce() called (1) every reboot(2) call before 0016's hold,
  (2) first thing in wuji_autoreset_now (timeout, crash-loop snapshot, held reboot 5 s later), (3) panic_trap_to_debugger before
  PE_panic_hook. series += 0068, 0069.
- scripts/build-wuji-legacy-display-27.py: after the Wi-Fi block: compile_cpp ShengAudioService.cpp -> llvm-objcopy (strip
  __DATA,__mod_init_func, globalize __GLOBAL__sub_I_ShengAudioService.cpp) -> data_const_strings() -> input_objects. Simulated on
  scratch: the late object has 0 bytes in __TEXT besides code (187 B __cstring moved to __DATA_CONST), initializer global.
- package/WujiAudio.cpp: pathUp()/pathDown() factored out of speaker(); serve section (setupShared, framesNow, syncPlayback,
  submitRing, tick, pump, startOutput ladder, stopOutput, abortOutput, serve, publishService, lockSoundThread, serviceUp); entry
  points sheng_audio_diag/memory/request; wuji_audio_quiesce(); globals native_audio_sync/requests/passed/pa/serve.
- package/WujiAudio.h: bit docs, wuji_audio_quiesce, native_audio_serve.
- package/BootLog.c: weak native_audio_serve + `[audio-serve]` row (format in __DATA_CONST).
- board.toml: wuji-f=0x42200af, log-audio=1 (line 991/1000, all args pass payload.py's regex).
- porting.toml audio area: paths + 0068/0069, configuration line, limits line.

## Compile checks (each file alone, cc1.py flags = the build's)
- WujiAudio.cpp: 0 warnings; sections: __TEXT only __text (literal16/literal8 from setupShared's vector stores removed with
  hide(); the weak sheng_buttons_press call made strong to avoid a __DATA,__auth_ptr), __DATA_CONST,__const 2527 (was 1854),
  __DATA,__common 560 (was 352).
- ShengAudioService.cpp: 0 warnings (late object as above).
- BootLog.c (its real recipe, BootLog.command.json): 64 warnings before and after (pre-existing shadowing), __TEXT,__cstring
  unchanged (15255), __DATA_CONST +91.
- WujiAudioAmp.c / WujiAudioI2c.c / WujiAudioPas.c (header): rc 0.
- kern_exec.c + 0068: rc 0 (-Wno-error: xnu's own warnings, 105 before and after); __TEXT,__cstring +125, __TEXT,__const +56.
- kern_xxx.c + 0069, debug.c + 0069: rc 0 with -Wno-error (same pre-existing warning count); weak ref pattern
  (`l_..$auth_ptr`, `.ptrauth`) identical to the existing boot_reset_watchdog reference.

## Kernel image (not built here; check after the build, diff against apfs-124's kernel.json segment_layout)
From the current native kernel (tree/build/.../mach.development.bcm2837.unstripped.noctf, Dec 16 11:50):
- __TEXT: used 0x2196f0 of a 0x21c000 mapping: >= 0x2910 bytes slack; this change adds ~181 B (0068 only). OK.
- __DATA: sections end at 0x...80e3ff8, segment ends 0x...80e4000: **8 bytes of slack**. This change adds ~3.5 KB (service vtables
  3184 + common 144, WujiAudio +208, 0069 auth_ptr 16): __DATA grows 0x1d0000 -> 0x1d4000. Placed at 0xfffffff00b834000; next native
  placement __LINKINFO 0xfffffff00bc58000; validate() refuses overlaps with retained segments at build time. Diff it.
- __TEXT_EXEC: ~11 KB more code (WujiAudio +7.5 KB, service 3.2 KB); code end (end of __KLD) 0xfffffff00b820000 vs native __DATA
  0xfffffff00b834000: 80 KB margin today.
- __DATA_CONST: +~1.1 KB, 12 KB slack.

## Expected console (Boot 1, wuji-f 0x42200af, log-audio=1)
After "audio: SPF ready after N ms" (no tone lines, no "amplifiers loaded"):
- audio: next: apps SMMU ... / smmu sCR0 ... / SMR lines (as apfs-123)
- audio: next: buffer 0xaf000000 + 0x10000 (low DRAM, Device mapping)
- audio: GPIO 123/122/125/124 control ... (pins)
- audio: PRM votes and 3072000 Hz bit clock -> 0
- audio: graphs accepted (failed steps 0)
- audio: service published (1, dry) after N ms        <- native_audio_service[0] = 1
- per StartIO: `audio: serve start K (dry): battery P%, amplifiers on 0, ladder ~130-160 ms, period N, zeros returned R: playing`
- per stop (5 s after StopIO + 80 ms tail):
  `audio: serve stopped (dry, stop): T ms, sent S returned S', lost 0, late L holes H, peak P, ahead A..B, lead X, resyncs 0, checks C maxgap G ms`
  (on an error: `audio: serve ABORTED (dry, <why>) ...`, why = amplifier fault / no buffer back for 200 ms / write not sent or refused / ladder / graphs)
- ~260 s: `audio: lock-sound press: 1`
No `audio amp ...: on/unmuted/down` lines may appear in Boot 1 (dry never calls the amplifiers).

## Expected BootLog rows (log-audio=1)
- `A ... mount4=5/0` (needs the addon with audio/ShengAudio.driver: runtime step, not part of this change)
- `[audio] st=80 status=0 ... map=<handle> sent=S done~S amps=3 ... starts=0` (starts = tone starts; 0 in a dry boot)
- `[audio-props] loads>=1 ... mix>0` (lock sound), `[audio-trace ...]` without a dropped-device pattern
- `[audio-service] st=1 opens>=1 closes=0 requests>=4 refused=0 maps>=3 press=1 peak=P/0 late=0 holes=0 written=...`
- `[audio-io] ahead=...` with ahead_min >= lead, skew small; `[audio-thread] ... clock=19200000/0`; `[audio-clock] step=0`
- `[audio-requests] T:0 T:2 ... T:1 T:3` near 260 s
- `[audio-sync] play resync=0..1 drift=a..b lead=L capture resync=0 short=0 passed=n`
- `[audio-buffer] pa=af000000`
- `[audio-serve] dry=1 warm_ms=~130-160 lost=0 starts=N refused=N faults=0 checks=C maxgap=G`
  Pass for Boot 1: lost=0 (else raise kLeadFrames to 40 periods and rerun), faults=0, sent==done in the stop line.
  maxgap (after review): check points right before and after ON and UNMUTE, and in the 8-slot fill loop, so the gap across UNMUTE
  is its own length (~44 ms) and steady-state gaps are 50 ms + one 20 ms answer wait or 30 ms write at most: G expected ~50-60,
  worst ~80 (b6 hard limit 100 ms).

## Behaviour notes / deviations from sheng (all wuji-side)
- syncPlayback counts from the end of the ladder (syncFirst), not the run's first period: the ladder queues 8 slots, and a base lead
  taken then would resync (skip 4 periods) once the queue settles at 4.
- serving=1 is set before publish (sheng: after) so a plug-in that maps at once does not get NULL.
- native_audio_sync[1]/[2] initialised at run time (keeps them in zerofill).
- -6 dB clamp (>>1) on every served sample, dry too; peak/late/holes/lost measured on the ring before the clamp.
- Starts after a failed or aborted run wait for the next StartOutput (startGen); amplifier faults and ON/UNMUTE failures latch the
  speakers off (dry from then on); 3 DSP stalls -> dry; battery < 30 % at a start -> dry; after quiesce -> dry.
- With 0x400 and no tone (battery low at boot) the scripts are loaded once at the first start with the battery >= 30 %.
- MEM_MAP is sent once (g->mapped): the tone's graph close leaves the map, so the service's pathUp after a tone does not map again.
