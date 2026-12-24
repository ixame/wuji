# NativeMetal on Wuji 840v2: port notes

Started 2026-12-22. Goal: replace the legacy AdrenoMetal/metal2vulkan/Turnip GPU
front end with UniXNU NativeMetal for Wuji (SM8850, Adreno 840v2, chip id
`0x44050a01`). The current stack is functionally present but backboardd crashes
in `libvulkan_freedreno` -> `NativeAdrenoMetal` (for example
`nmb_compute_pipeline_new_with_options`) after Chrome/Metal workloads.

## What already exists

- Wuji has its own 840v2 kernel GPU driver `package/WujiGpu.c` (from
  UniXNU-pudding) and IOKit user client `WujiAdrenoUserClient.cpp`.
- The user/client connection class is `AGXDeviceUserClient`, and
  `WujiAdrenoPublish.cpp` publishes the staged AGXAccelerator service. The
  NativeMetal transport opens AGXAccelerator with type `0x4147` and uses the
  `'NTNL'` tunnel plus the NativeAdreno ABI. This is the same ABI family the
  current AdrenoMetal stack uses.
- Wuji's ABI is v2, implemented through Method 20, but does not implement
  SubmitManifest/GetSurfaceGen and does not advertise the corresponding Query
  flags. The current mainline Adreno740 ABI also has Method 21
  SubmitManifestFlex and scoped-import flags. NativeMetal 24d1597/7b8620c
  tests for these and has fallbacks to older methods; this needs to be
  verified against Wuji's actual Query reply.
- NativeMetal at 24d1597/7b8620c only supports Adreno 740/750. It has
  `rust/backend-xnu-adreno`, `cpp/air-to-nir`, `rust/metal-plan`,
  `cpp/pm4-a740`, `rust/native-metal-v2-ffi`, and the objc front end
  `objc/NativeAdrenoMetalV2`.
- UniXNU's build script `scripts/build-native-metal-plugin.py` produces a
  `NativeAdrenoMetal.bundle`. Wuji's legacy addon instead carries an
  AdrenoMetal-built `NativeAdrenoMetal.bundle` (plus AppSync and other
  layers). A plugin swap is the quickest bring-up vehicle, but a full addon
  rebuild needs to be done for a clean deliverable.

## Work phases

1. **Baseline plugin build and swap.** Build NativeMetal ios27 with the
   existing A740 profile, swap its bundle into a copy of the working Wuji
   addon, boot and collect the first failure. This tests the AGX service,
   ABI Query/fallbacks, io service properties and addon loading.
2. **840v2 device profile.** Add a device-specific profile instead of the
   A740 constants: chip id `0x44050a01`, GMEM/VA layout, bank/UBWC settings,
   alignment, GPU memory properties and feature caps. Check the Query reply
   from WujiGpu and reconcile it with `backend-xnu-adreno`.
3. **PM4/IR3 backend.** Port or add the 840v2 PM4 emit path and register
   tables (`cpp/pm4-a740` is A740-specific). Use WujiGpu's 840v2 bring-up
   data and Mesa's a8xx descriptions as references. This is the largest,
   riskiest part; it must cover the subset Metal/QuartzCore actually emits,
   not merely bring-up commands.
4. **Integration and validation.** Rebuild the addon with AppSync, boot,
   check that backboardd/QuartzCore use NativeMetal rather than the
   AdrenoMetal/Turnip plugin, run GeometryTest and Chrome workloads, and
   compare crash behavior and performance against the current stack.

## Open questions / risks

- A840v2 is Gen 8, not A740. Shader ISA features and CP/PM4 register offsets
  must not be assumed identical without a table-by-table check.
- NativeMetal's support for Wuji's older advertised flags must be confirmed.
  A missing `SubmitManifest`/`SubmitManifestFlex` could force slow paths or
  fail startup.
- WujiGpu is Wuji's own driver, not UniXNU/Adreno740. NativeMetal currently
  names the latter in its backend. Reuse the Wuji AGX publisher / ABI, not the
  full Adreno740 KMD.
- The current AdrenoMetal/Turnip crash is not evidence NativeMetal will be
  stable on 840v2. Give the port a separate boot/test image and a rollback
  path; do not overwrite a working `images/` file.

## Branches/build roots

- Wuji worktree: `nm-build/wuji` (branch `feat/nativemetal-840`, parent
  6993be5), with `nm-build/UniXNU` -> the isolated merge clone.
- Do not reuse the shared `UniXNU` or main Wuji worktree for experimental
  edits. Keep old `images/appsync-273-daily-as` as the rollback image.

## 2026-12-22 baseline milestone

- Checked out NativeMetal `7b8620c` (latest main at the time) in the
  isolated UniXNU clone, copied the shared Mesa compiler source/build caches
  into the clone, and passed
  `build-native-metal-plugin.py --target ios27 --check-env`.
- Built `/Users/huhu/code/unixnu/nm-build/nm-plugin27` from that source:
  604 PAC trampolines, 0 Turnip/Vulkan dependencies, CDHash
  `ffd362ae3087be4bba1cd081b7627574d6c48b36`. This is an Adreno740
  baseline plugin, not an 840 port.
- Prepared `/Users/huhu/code/unixnu/nm-build/nm-addon-1222`: a copy of
  `addons/ir3-fix-1222` with the `addons/NativeAdrenoMetal.bundle` files
  replaced by the NativeMetal build and the new plugin CDHash appended to
  `owner-trust.bundle` (13 -> 14 modules). Other addon layers (AppSync,
  audio, Bluetooth, Wi-Fi) are unchanged. Older
  `libvulkan_freedreno.dylib` remains in the bundle but is no longer used by
  the NativeMetal plugin.
- Next: build a test boot image with this addon and collect the first boot
  log.

Correction after reading the actual init paths: on iOS both the old
AdrenoMetal plugin and NativeMetal return nil when the Metal framework passes
port 0; Metal is expected to provide the non-zero port. The old plugin's
`IOServiceGetMatchingService("IOAcceleratorES")` is only for its separate
user-client test thread, not the normal device-create fallback. Do not add a
port=0 lookup without evidence; the likely first gates are NativeMetal's
supported-chip check and A840v2 backend constants.

## 2026-12-22 16:00 full rebuild test images

- The first attempt used `fast-payload.sh` with the old `UniXNU/out` kernel
  (06:07) and the NativeMetal addon; the device never enumerated USB after
  fastboot (no Android/ADB/iOS for >4 min). That kernel was not a known-good
  kernel, so this is not evidence about NativeMetal. The image
  `images/appsync-273-native-metal-baseline/boot.img` (sha256
  `3a68333f…`) should be ignored as a test vehicle.
- Rebuilt the full image from the same source combination that produced the
  IR3 image: Wuji main 6993be5 + shared UniXNU `feat/ipados-27.3-24C69`
  `68af6af`, with the IR3 addon for the control and the NativeMetal addon
  for the experiment. Both have identical kernel.macho
  sha256 `eb65847bf3a50571d5ffac9f1efe77050dd2b2ab9ef785b05cdc90f6edcb01f0`
  and only differ in the GPU addon.
- Control image: `images/appsync-273-standard-rebuild/boot.img` sha256
  `5c6f8aa33c5775ebe87c4ec71f256302ac6e221bf7e4d96e1698767a9f05f448`.
- NativeMetal image: `images/appsync-273-native-metal-baseline-2/boot.img`
  sha256 `47ab76f0bac773ed33b59512d7b2367d8202cf91af48b7481119eba8350b3dc0`.
- Both were built with `WUJI_KERNEL_ARGS='wuji-map=67903739'`; args were
  then rewritten **equal length** to AppSync (`wuji-f=0x5aa01fe` ->
  `0x25aa01fe`) and `wuji-autoreset=900` -> 0 (one space pad). Boot order:
  control first to verify the kernel, then NativeMetal.

## 2026-12-22 evening: first A840v2 bring-up (device created, fences hang)

### Working boot vehicle

- A full rebuild from Wuji `6993be5` + current shared UniXNU produced kernel
  `eb65847b…`; it reached SpringBoard but XDCI never received a host IRQ
  (USB not enumerated). A 0996 rebuild and a `WUJI_GOP_DIR` rebuild also did
  not reproduce the earlier working kernel. The working kernel extracted
  from the IR3/daily images is
  `f59326aec20c91a0d2263a18e538b73a30d493b12f4a3f7ae2289f74820550a2`
  (old Data seed UUID `AA0D636D-…`). New builds used a different Data seed
  UUID `C8529906-…`; the old kernel with the new payload panicked in
  `offline scratch Data mount failed`.
- The usable bring-up base is therefore the old IR3 payload (old `f593`
  kernel + old Data seed), with only the GPU addon/trust and
  `unixnu.toml` args replaced. This is a test vehicle, not the final
  reproducible full build.
- Timeout reset was verified repeatedly: `wuji-autoreset=900` images return
  to Android after 937 s, and test images with 300 s return after ~337 s.
  Do not use the old `autoreset=0` or `autoreset-clean` shortcuts.

### Images and results

| image | sha256 | changes / args | result |
| --- | --- | --- | --- |
| `images/appsync-273-nativemetal-oldbase/boot.img` | `9e52d3c9…` | old base + NativeMetal 7b8620c (A740-only), `wuji-autoreset=900` | USB works. `SBRendererService` crashes at ~2 min (`NUDevice.GPU` → `_NUAssertFailHandler`); no method 11 call: the chip gate rejected `0x44050a01`. |
| `images/appsync-273-nativemetal-840-v1/boot.img` | `05c1e6ba…` | v1: accept A840, canonical 0x44050a31, AIR gen8, GMEM 16 MiB | Passes chip gate: AGX method 11 (CREATE_QUEUE) is called and returns `0xe00002c7`. Survived to the 900 s auto-reset in this boot. |
| `images/appsync-273-nativemetal-840-v2/boot.img` | `5c8f6b54…` | v2: CREATE_QUEUE unsupported → implicit queue 0 | BO_MAP (method 3) fails repeatedly with `0xe00002c7`; backboardd critical crash, reboot at 73 s. |
| `images/appsync-273-nativemetal-840-v2-c0/boot.img` | `011588b1…` | v2 + boot arg `wuji-gpu-coherent=0`, `wuji-autoreset=300` | BO_MAP passes. Scoped submit (3872 B) returns `0xe00002c2`, legacy fallback is expected. Fence 4/5 time out at 60 s; no panic; auto-reset after 337 s. |
| `images/appsync-273-nativemetal-840-v3/boot.img` | `3dee5ea4…` | v3: A840 forces linear texture/scanout layout via existing env switches | Same fence 4/5 timeouts (~107 s); auto-reset after 338 s. UBWC4 is not the only blocker. |
| `images/appsync-273-nativemetal-840-v4/boot.img` | `330765b6…` | v4: prepend `CP_THREAD_CONTROL(BOTH)` in the first IB1 preamble (A840 env) | Same fence 4 timeout; auto-reset after 337 s. |
| `images/appsync-273-nativemetal-840-v5/boot.img` | `0b4532d7…` | v5: FFI inserts a standalone `[0x70970001, 3]` first IB on every A840 submit | Same fence 4 timeout (~98 s); SpringBoard 30/backboardd 63 alive. Thread-mode hypothesis ruled out. |
| `images/appsync-273-nativemetal-840-v6-debug/boot.img` | `899f6cdf…` | v5 + `pandora_gpu_metal=1`; **args actually 1031 B** | No iOS USB/ADB from 22:48 to 23:13; the 1500 s cycle timeout expired without Android. Likely boot-args truncation (>1024) lost `wuji-f` (XDCI). Not a valid GPU test; host USB then stayed absent until physical recovery. |
| `images/appsync-273-nativemetal-840-v6b-debug/boot.img` | `5ca39012…` | v6 with offline-hid args removed; **actual args 966 B**, watchdog on, `wuji-f`/autoreset=300/coherence=0 preserved | Booted 12:37:26, iOS USB online. `[PUGPU] HANG`: `cp int 0x30000` = BV CP_REGISTER_PROTECTION_ERROR (0x10000) + CP_ILLEGAL_INSTR_ERROR (0x20000). fence 4 stalled at IB1 word 528/1147. |
| `images/appsync-273-nativemetal-840-v7/boot.img` | `faeae507…` | v7: A840 `NM_A840_SKIP_A740_STATIC_INIT=1` skips A740 static_pkt4/static_ctx (still emits cache invalidation, SP_UPDATE, WFI, draw-state clear, BR switch) | **CP errors gone** (`cp int 0`, `hw fault 0`); client 0 fence 3–8 completed (10 s: ring timestamp 7 == issued 7, rptr==wptr==449); subsequent client 1 (iconservicesagent) fence 9 stalls: ring timestamp 8, issued 12, BR/BV IB1 rem=0, 4 draw-state groups, no CP int. Needs next-step analysis. |

Full BootLogs:
`captures/appsync-273-nativemetal-oldbase-3/`,
`captures/appsync-273-nativemetal-840-v1-1/`,
`captures/appsync-273-nativemetal-840-v2-1/`,
`captures/appsync-273-nativemetal-840-v2-c0-1/`,
`captures/appsync-273-nativemetal-840-v3-1/`,
`captures/appsync-273-nativemetal-840-v4-1/`,
`captures/appsync-273-nativemetal-840-v5-1/`,
`captures/appsync-273-nativemetal-840-v6-debug-1/`,
`captures/appsync-273-nativemetal-840-v6b-debug-1/`,
`captures/appsync-273-nativemetal-840-v7-1/`.
Filtered PUGPU lines are in
`nm-build/evidence/nativemetal-840-pugpu-lines.txt`; the
`SBRendererService` crash is
`nm-build/evidence/SBRendererService-2026-12-22-054345.ips`
(05:43:45 -0800 = 21:43:45 SGT).

### A840v2 code changes (NativeMetal branch `feat/wuji-840v2`)

- `schema/{include,rust}`: add `ADRENO840_CHIP_ID=0x44050a31`,
  ABI alias `ADRENO840V2_ABI_CHIP_ID=0x44050a01`, accept both, and add
  A840 GMEM/UBWC metadata (18 MiB at 64 MiB, UBWC 6.0, HBB 16, swizzle 6,
  macrotile 1). `canonical_adreno_chip_id()` maps the Wuji ABI id to Mesa's
  Adreno 840 id.
- `README`: still says 740/750; A8xx PM4 is not ported.
- `rust/backend-xnu-adreno`: canonicalise `dev_info.chip_id` before the gate;
  CREATE_QUEUE/CREATE_QUEUE-unsupported falls back to Wuji's implicit queue 0.
- `cpp/air-to-nir`: accept A840 and Mesa `fd_dev_gen == 8`; canonicalise id
  before `fd_dev_info_raw`. Mesa 85fda3b has `GPUId(0xffff44050A31)`
  "Adreno (TM) 840", `CHIP.A8XX`, gen2 props, 6 CCU / 3 slices.
- `rust/metal-plan`: A840 GMEM usable set conservatively to 16 MiB until
  CCU/VPC reserve is calibrated (A740 paths are still used for layout math).
- `objc/NativeAdrenoMetalV2`: in `NMV2BackendBox -initWithAcceleratorPort:`,
  for A840 set `NM_DISABLE_UBWC_SCANOUT`, `NATIVE_METAL_DISABLE_HEAP_UBWC`,
  `NATIVE_METAL_DISABLE_HEAP_DEPTH_UBWC`, `NATIVE_METAL_DISABLE_HEAP_TILED`
  and make the depth helper honour the tiled-disable env. This is a
  bring-up-only linear fallback; UBWC 6.0 is not implemented yet.
- v4/v5 experiments: `ib_writer.cpp` option to prepend `CP_THREAD_CONTROL(BOTH)`
  at IB1 preamble, and `native-metal-v2-ffi` insertion of a standalone
  two-word `[0x70970001, 3]` IB for A840. Neither removed the fence timeout,
  so Wuji's A840 outer-thread BR heuristic is not the (only) cause.
- `metal-plan` still uses A740 UBWC4/TILED_6_3 constants and A750-specific
  branches; A840 is not a complete profile.

### Current blocker and next work

- The A840 device is now created, BO_ALLOC/BO_MAP succeed with
  `wuji-gpu-coherent=0`, and the first legacy submit puts 341 words on the
  Wuji ring (`WPTR 341 written (fence status 00000000)`). The CP never
  advances fringe; client fences time out after 60 s, without a CP fault or
  panic line. This is the first GPU command-stream issue, not (only) UBWC.
- Ruled out so far: chip gate (v1 passes), implicit queue (v2 fallback),
  coherent BO_MAP (`wuji-gpu-coherent=0` in v2-c0), UBWC4/linear layout
  (v3 vs v2-c0), and Wuji's A840 first-IB/outer-thread heuristic (v4/v5).
  The remaining highest-probability cause is the A8xx PM4/register/command
  stream still being generated by the A740 emitter (`cpp/pm4-a740`), or an
  A8xx CP/state-init register value that stalls execution before the fence.
- **GPU hang dump discovery:** the old working `f593` kernel contains
  `gpu_hang_dump`/`gpu_watch` (`strings /tmp/ir3-kernel.macho | grep 'HANG:'`).
  It is started only when the boot arg `pandora_gpu_metal=1` is present (the
  usual `wuji-gpu-metal=1` does not start it). `gpu_watch` dumps
  ring/RPTR/WPTR, CP fault registers, per-pipe IB bases and the stuck IB
  dwords after ~5 s without progress. v6b-debug is ready to collect this.
- **Boot-args length:** the valid v5 TOML was 1011 B; v6 added
  `pandora_gpu_metal=1` and reached 1031 B, after which iOS never enumerated
  USB (very likely the >1024 boot-args limit cut `wuji-f=0x25aa01fe` at the
  tail). v6b removes the three `offline-hid-*` args and keeps the debug win.
  Do not validate args by `re.search` over FAT32 image bytes: mcopy may
  leave the previous file contents in free clusters, so that reads a stale
  copy. Extract `::/EFI/UniXNU/unixnu.toml` with mcopy and read that file.
- **v6b → v7 result (2026-12-23 12:37–12:48):** with the watchdog active,
  client 0 (backboardd) returned `cp int 0x30000` at fence 4, IB1
  word 528/1147. The bits are BV register protection + illegal instruction,
  pointing at NativeMetal's A740 `static_pkt4/static_ctx` writes (SP
  chicken bits, SP_DBG_ECO_CNTL, PC_MODE_CNTL, VFD/GRAS quality regs, etc.)
  being invalid/protected on A8xx. Skipping that static-register block on
  A840 (v7) removed the CP error and let backboardd's fences 3–8 complete
  and retire (`ring timestamp 7 == issued 7`, `rptr == wptr == 449`).
- v7's remaining hang is different: client 1 (`iconservicesagent`) fence 9
  is pending while ring timestamp is 8 (issued 12), both pipes' IB1 have
  `rem=0` (fully fetched), `cp int 0`, `hw fault 0`; its 1063-dword IB has
  4 draw-state groups and no nested IBs. So the next issue is not a CP
  exception: it is an A8xx draw/state or BV/BR synchronization stall.
  Candidate mechanisms to test next: missing required A8xx static/context
  registers (restore only the A8xx-safe subset from Mesa
  `a8xx_base_raw_magic_regs`), or client 1 running on a `CP_THREAD_BOTH`
  continuation job (Wuji's A840 comment says continuation jobs on BOTH
  hang; v5/v7 prepend `CP_THREAD_CONTROL(BOTH)` to every submission).
- Evidence for v6b and v7:
  `nm-build/evidence/nativemetal-840-v6b-hang.txt` and
  `nm-build/evidence/nativemetal-840-v7-hang.txt`.

## 2026-12-23 afternoon: A8XX register variants in static_ctx

Goal of this pass: keep CP protection/illegal-instruction errors away while
restoring the per-context state a real draw needs. All test images use the
v6b args (966 B, `pandora_gpu_metal=1`, `wuji-autoreset=300`,
`wuji-gpu-coherent=0`, `wuji-f=0x25aa01fe`).

| image | sha256 prefix | change | result |
| --- | --- | --- | --- |
| `images/appsync-273-nativemetal-840-v8/boot.img` | `2a8f9210…` | restore full static_ctx (A7XX variants), keep static_pkt4 skipped | CP error returns at fence 4: `cp int 0x30000`. |
| `images/appsync-273-nativemetal-840-v9/boot.img` | `8399b7f4…` | remove A7XX-only `SP_UNKNOWN_AB22/B310`, add A8xx `SP_UNKNOWN_AB23` | still `cp int 0x30000`. |
| `images/appsync-273-nativemetal-840-v10/boot.img` | `d2c74cde…` | further remove A7XX-only `VPC_RAST_STREAM_CNTL_V2` | still `cp int 0x30000`. |
| `images/appsync-273-nativemetal-840-v11/boot.img` | `dc6a72fb…` | use A8XX variants/offsets for 31 static_ctx registers and `__GRAS_QUALITY_BUFFER_BASE<A8XX>` | **CP error gone** (`cp int 0`); client0 fences 4–7 complete; client1/iconservicesagent fence 8 still pending. |

Why the variants matter: Mesa's register XML gives different offsets for the
same register name on A7XX vs A8XX. Examples: `SP_GFX_USIZE` 0xab20→0xab09,
`GRAS_CL_VS_CLIP_CULL_DISTANCE` 0x8001→0x8201, `VPC_PC_CNTL` 0x9109→0x930f,
`PC_CNTL` 0x9b00→0x9b01, `GRAS_QUALITY_BUFFER_INFO` 0x80f5→0x808e. NativeMetal
was writing the A7XX offsets on A8xx; using A8XX variants removed the BV CP
register-protection/illegal-instruction errors.

v11 HANG: `ring timestamp 7, issued 11, cp int 0, hw fault 0`, both BR/BV IB1
`rem=0`; client1's 1250-dword IB has 4 draw-state groups and no nested IBs.
So the remaining issue is a GPU draw/state stall with no CP exception, not
the earlier static_ctx protection fault.

TODO / compatibility note:

- In this experimental branch the regular `static_ctx` array now uses A8XX
  variants globally; A740/A750 builds need a separate A7XX array or a runtime
  branch before this can be merged upstream. The goal of these images is
  Wuji 840v2 only.
- Next: add the missing A8xx `raw_magic_regs` from Mesa
  (`a8xx_base_raw_magic_regs`: A8XX_PC_UNKNOWN_980B=0x00800280,
  A8XX_PC_MODE_CNTL=0x00003f00, A8XX_RB_RESOLVE_CNTL_5=1, the
  GRAS_BIN_FOVEAT_XY_FDM_OFFSET block, RB_UNKNOWN_8819..881E, plus A8xx-new
  SP_ALPHA_TEST_CNTL / SP_PERFCTR_SHADER_MASK / RB_A2D_DEST_BUFFER_ARRAY_PITCH)
  and then port the remaining A7XX draw-state register variants.
- Evidence:
  `nm-build/evidence/nativemetal-840-v11-watch-hang.txt`; full BootLogs in
  `captures/appsync-273-nativemetal-840-v8-1/` … `-v11-1/`.
- Next: port the A8xx PM4/register emission. `cpp/pm4-a740` is still A740;
  compare against Mesa `fd6`/`a8xx` and Wuji's A840 AdrenoMetal/Turnip
  register tables. Check the CP state (RPTR, SQE/CP fault registers) in
  WujiGpu before/after a minimal single-IB submission.
- Proper UBWC 6.0 layout is still required: the Wuji GetDeviceInfo reports
  `ubwc_version=6`, while NativeMetal only implements UBWC 4.0
  (`nm_a740_compute_ubwc4_layout`, `NM_LAYOUT_UBWC_4`). The v3 linear mode
  is a diagnostic fallback, not a final profile.
- Coherence: Wuji's `gpu_coherent` defaults to 1, so Query advertises
  `OwnedCoherent`; NativeMetal then asks for `writeback=1, shareability=3`
  but Wuji's BO_MAP accepts only `writeback=0, share=2`. The `v2-c0` boot
  arg is a workaround. Fix one side properly: make Wuji BO_MAP honour
  coherent maps, or make NativeMetal clear/ignore `OWNED_COHERENT` when the
  KMD rejects it (rather than disabling coherence globally).
- Full-image reproducibility: solve the kernel/USB mismatch (old f593
  kernel works; 6993/0996 rebuilds don't enumerate iOS USB). Until then the
  NativeMetal test images use the old IR3 payload base, with the original
  `images/ir3-fix-1222` retained for rollback.
- The third-party-app 4:3/Full Screen Apps issue is independent and has no
  new result in this phase.

## 2026-12-23 afternoon, second pass: v12–v15

All images carry the same v6b 966-byte args (watchdog, autoreset=300,
coherence=0); only gpuaddon/plugin changes.

- **v12** (`images/appsync-273-nativemetal-840-v12/boot.img`, sha
  `fd8e3f86…`): v11 + A8xx raw magic registers
  (`GRAS_BIN_FOVEAT_XY_FDM[0..5]=0`, `RB_UNKNOWN_8819..881E=0`,
  `RB_RESOLVE_CNTL_5=1`, `PC_UNKNOWN_980B=0x00800280`,
  `PC_MODE_CNTL=0x00003f00`, `SP_PERFCTR_SHADER_MASK=0x3f`,
  `SP_REG_PROG_ID_3=0xfc`, `A8XX_SP_ALPHA_TEST_CNTL=0`,
  `RB_A2D_DEST_BUFFER_ARRAY_PITCH(A8XX)=0`). CP errors remain absent, but
  client1/iconservicesagent fence 8 still stalls with `cp int 0`, BR/BV IB1
  `rem=0`, 1278 words, 4 draw-state groups. So missing raw magic is not the
  remaining cause.
- **v13** (`…v13/boot.img`, sha `fca51ccf…`): v12 with
  `NM_A840_FIRST_IB_BOTH=0` (no BOTH preamble at all). **Fence 4 hangs
  immediately** (ring timestamp 3/issued 4, cp int 0, BR IB1 1084 words).
  Confirms Wuji's note: A840 needs the first real job on BOTH.
- **v14** (`…v14/boot.img`, sha `d9d92316…`): v12 with FFI every-submit BOTH
  removed, leaving only ib_writer's per-process one-shot BOTH first IB.
  Fence 4 completes, **fence 5 (next job, outer BR) hangs** (ring timestamp
  4/issued 5, cp int 0). With NativeMetal's IB1 still internally switching
  to BOTH during static init, per-process-one-shot scheduling is not enough;
  v12's every-submit BOTH remains the furthest-progressing mode.
- **v15** (`…v15/boot.img`, sha `23412e8d…`):
  v12 + `NATIVE_METAL_SKIP_SHADERS=1` + `NATIVE_METAL_SKIP_COMPUTE=1`.
  **The ring ran free**: at 40 s ring timestamp 30 == issued 30 (client1
  iconservicesagent 23 submits/fence 30); at 45 s **ring timestamp 817 ==
  issued 817**, rptr==wptr, cp int 0, client1 723 submits/fence 808. So the
  remaining stall is **shader/compute execution**, not VPC attr buffer, CCU,
  or draw-state initialization.
- Next: v16 skips compute only (shaders enabled) to separate compute vs
  shader. If it stalls again the culprit is shaders (AIR/IR3 for A840); if it
  runs free the culprit is compute pipeline state/execution.

Evidence files: `nm-build/evidence/nativemetal-840-v{12,14,15}-watch-hang.txt`.

## 2026-12-23 afternoon, third pass: v16–v18 (shader is the remaining stall)

- **v16** (`…v16/boot.img`, sha `608e6ca4…`): v12 + `NATIVE_METAL_SKIP_COMPUTE=1`
  only (shaders enabled). Still stalls at client1/iconservicesagent fence 8
  (40 s: ring timestamp 7, issued 8, submit 1, cp int 0). Combined with v15
  (skip both ⇒ ring free) this proves **render shader execution** is the
  remaining stall, not compute and not VPC/CCU/draw-state init.
- **v17** (`…v17/boot.img`): converted **351 `(A7XX)` pack calls in runtime
  sources/tests to `(A8XX)`** wherever Mesa has an A8XX variant (284 in
  runtime: sysmem_3d 133, emitter 83, gmem_a740 46, ib_writer 22; plus 67 in
  tests). Includes PC_CNTL 0x9b00→0x9b01, PC_VS_CNTL 0x9b01→0x9b02,
  PC_PS_CNTL 0x9806→0x9b06, SP_WINDOW_OFFSET 0xab21→0xab07, etc. Compiles;
  still stalls at client1 **fence 9** (ring timestamp 8/issued 12, cp int 0,
  BR IB1 init 0x4fe=1278 words, no CP errors). So runtime variant offsets are
  not the complete shader fault.
- **v18** (`…v18/boot.img`): Air C ABI now overrides A840
  `has_early_preamble` (Mesa A840 inherited `has_early_preamble=true` from
  `a7xx_gen3`, but NativeMetal's A8xx early-preamble state is not ported);
  `NM_AIR_DISABLE_EARLY_PREAMBLE=1` is set for the diagnostic. Result pending.
- Remaining suspects if v18 still stalls: early-preamble IR3/state vs other
  Mesa A840 properties (e.g. load_shader_consts_via_preamble is still false),
  AIR → NIR lowering assumptions, or A8xx-specific shader constraints.

Evidence: `nm-build/evidence/nativemetal-840-v{16,17}-watch-hang.txt`.

## 2026-12-23 afternoon, fourth pass: v19–v20 (A840 VPC attr + GMEM layout)

- **v19**: v18 + allow `emit_a750_vpc_attr_buf` on A840, but still using
  A750's VPC attr offsets/sizes (GMEM 0x2B8000, SYSMEM 0x1E0000) and only
  the 3 core VPC/PC attr regs. Still stalls at client1 fence 8 (IB 1300
  words), cp int 0. So A750 offsets are wrong for A840.
- **v20**: A840 uses its real 18 MiB GMEM layout (Mesa
  `fd6_gmem_cache.h fd6_calc_gmem_cache_offsets`, A840 num_ccu=6,
  gmemsize=0x1200000):
  - gmem: VPC attr 0x1188000 / pos 0x1164000 / BV pos 0x11D0000;
    color CCU 0x114C000, depth CCU 0xFCC000.
  - sysmem: VPC attr 0x1110000 / pos 0x10B0000 / BV pos 0x11D0000;
    color CCU 0xFF0000, depth CCU 0xED0000.
  - `emit_a750_vpc_attr_buf` now writes all 9 A8xx registers
    (VPC/PC_ATTR + VPC/PC_POS + VPC/PC_BV_POS) for A840.
  - Three `RB_CCU_CACHE_CNTL` sites (gmem preamble, gmem epilogue sysmem,
    sysmem pass) use A8xx fields and these offsets/fractions.
- **v20 result: the ring runs free with shaders enabled.** 10 s: ring 6==6;
  40 s: ring 95==95 (client0 5 submits/fence94, client1 74 submits/fence82);
  45 s: ring 866==866; 50 s: ring 1536==1536; 85 s: **ring 2228==2228**,
  rptr==wptr, cp int 0, client1 1397 submits. **0 HANG, 0 fence timeout**.
  This is the first time NativeMetal A840 executes real shader/draw work
  through hundreds of submissions.
- New issue: 3 early SMMU faults (45–55 s), far `0x0000030818806880`
  (fsr 0x80000402, then 0x00000400) and `0x000100a4188068c0`
  (fsr 0x80000402); no more after 55 s. Ring/fences still complete; likely
  an A8xx VA/UBWC/layout issue to chase next. UI screenshot unavailable
  (`idevicescreenshot`: screenshotr service invalid / DeveloperDiskImage
  not mounted).
- This image also has A840 early preamble disabled
  (`NM_AIR_DISABLE_EARLY_PREAMBLE=1`), which v18 alone did not fix but is
  retained while the A8xx preamble state is not ported. Runtime/adreno
  register variants (351 calls) were switched from A7XX to A8XX globally
  for the A840 port; A740/A750 compatibility still needs conditionalization.

Evidence: `nm-build/evidence/nativemetal-840-v20-watch-smmu.txt`.

## 2026-12-23 evening, fifth pass: v21–v38 (shaders + compute write; UI hangs)

### Test-report freshness bug

Earlier reports were read without proving a new launch wrote them.  MetalRenderTest
now writes a random `token`, pid, `systemUptime`, and we poll until the token
changes.  v21/v22 results were therefore re-tested carefully.  This is essential
for every future MetalRenderTest run.

### A8xx state fixes and the compute breakthrough

- **v23**: A8xx **viewport** layout is different from A7XX:
  `GRAS_CL_VIEWPORT` 0x82d0, `GRAS_SC_VIEWPORT_SCISSOR` 0x8270,
  `GRAS_CL_VIEWPORT_ZCLAMP` 0x80c0, and per-viewport
  `RB_VIEWPORT_ZCLAMP_MIN/MAX_REG` at 0x88b0/0x88c0.  Those array-derived
  field macros were missed by the v17 register-name scan.  Added A8XX macros
  and per-viewport RB clamps; `bunch` capacity 164→256.  Triangle still red.
- **v24**: added A8xx `PC_VS_INPUT_CNTL` (0x9b0c) sideband.  v30 added it to
  the binning pipeline and set sideband_cnt=3; v32 rewrote it after
  SP_UPDATE_CNTL/VS state (Mesa emits it from tu6_emit_vfd_dest as per-draw VS
  state).  Still red.
- **v25**: boot args `pandora_gpu_flushall=1 wuji-gpu-flush-dirty=0` (args 1012 B)
  did not change shader behavior; CPU cache coherence is not the issue.
- **v26/v27**: A8xx compute `SP_CS_CNTL_0/WGE/WIE` must use **THREAD128**
  (`supports_double_threadsize=false`), while `SP_PS_WAVE_CNTL` threadsize is
  ignored by the A8xx pack.  This did not fix compute by itself but is kept.
- **v28**: AIR compiler definitely targets **A840**: `AIR-REQ chip=0x44050a31`,
  `AIR-DISASM reflChip=0x44050a31`; `kmain` is valid A8xx IR3 (128 B, instrlen=1)
  and contains `stib.b.untyped.1d.u32.1.imm.base0` + immediate 0x12345678.
  This proves the compute failure was **not** compiler target or empty code.
  (The debug capture flags/logs are still in the tree for now.)
- **v29 — first compute success**: A8xx **buffer descriptor layout** differs
  from A7XX.  Mesa `tu_descriptor_set.h` moves buffer addresses to
  `A8XX_TEX_MEMOBJ_0/1.INSTANCE_DESC_BASE_LO/HI`, and the other fields move
  (type/struct_size in d1, width/height in d2, fmt/swap/swizzle in d3, tile in
  d4).  NativeMetal's `nm_a740_pack_buffer_descriptor` was still writing the
  A6xx/A7xx layout.  Added `nm_a740_descriptors_set_chip_id()` (called from
  ObjC after `nm_v2_device_get_info`) and A8xx branches in
  `nm_a740_pack_buffer_descriptor` / `_u8` using a local A8xx field helper set.
  MetalRenderTest then reported **compute value=0x12345678** (prefill
  0xaaaaaaaa was overwritten), with a fresh token and `vsdbg/fsdbg` debug
  later added.  UBO descriptors (`A6XX_UBO_0/1`) are unchanged on A8xx.
- **v30–v36**: additional A8xx state, none of which fixed the render test:
  - v31 `GRAS_RAST_CNTL(poly_mode)`, `GRAS_SU_STEREO_CNTL`, `RB_PS_CNTL`;
  - v33 direct/indexed/indirect draw `VIS_CULL=IGNORE_VISIBILITY` for A840;
  - v34 `RB_LB_PARAM_LIMIT(primallocthreshold=7)` (Mesa A8xx adds it next to
    SP_LB_PARAM_LIMIT);
  - v35 A840 FS `threadsize` follows the shader's DOUBLE_THREADSIZE flag only
    (no legacy `full_regs<=12 → THREAD128` fallback);
  - v36 force `disable_fs=false` on A840 (Fast-Z FS-disable path).
  Vertex-shader debug stores proved **VS executes** (`vsdbg=0x11111111`); a
  center point shader and attribute-based VS both left `fsdbg=0` and the
  center pixel at clear red, so before v37 the rasterizer produced no
  fragments.

### v37 — screen scissor A8XX offset (the render/FS enabler)

- Another missed **array-derived** macro: NativeMetal emitted
  `GRAS_SC_SCREEN_SCISSOR_TL/BR(A7XX, idx, ...)`; A8xx moved this array from
  **0x80b0 to 0x8240**.  v37 switches those calls to A8XX (including the
  contiguous `sc0` anchor).  This is what finally lets the fragment shader
  stage run.
- v38 also fixes the last remaining missed array macro
  `VPC_VARYING_LM_TRANSFER_CNTL_DISABLE(A7XX → A8XX)`; verified no other
  A7XX/A6XX package-macro with an A8XX counterpart remains outside the
  intentionally A740-only static block (TPL1 bicubic weights there).
- **After v37/v38 System UI actually starts rendering**: Wuji console capture
  `captures/appsync-273-nativemetal-840-v38-4/console-wuji.txt` shows
  `[PUGPU-UC] client 0 fence 4/5 timeout 60000 ms (backboardd)` and
  `client 2 fence 6 timeout` (iconservicesagent); SpringBoard waits on
  backboardd.  No SMMU fault was logged in this run.  DVT `proclist` works,
  but `dvt launch`/`screenshot` hang because SpringBoard cannot activate apps.
  This is a new stage (previous builds were all black / shaders no-op), not
  a regression to the old state.
- A fresh boot of v38 with an early-run MetalRenderTest (runs Metal before
  `UIApplicationMain`) can still not be launched after SpringBoard hangs;
  the v38-4 DVT launch at ~+5 s did create a process pid, but it was the old
  view-controller-run app and wrote no report.  Next attempt: keep early-run
  app installed and launch at the ~+5 s window before backboardd hangs (v38-6
  job was started for this).

### Current state / next steps

- Latest image: `images/appsync-273-nativemetal-840-v38/boot.img`, sha256
  `8b581fcff665430cca7decd7cc6163af081dbca568caff19304c3caba4036da6`
  (args 966 B, auto reset=300, watchdog retained; plugin CDHash
  `6f50650b445f9cfff2108170284ddeeffc648f9e`).
- NativeMetal commits: `9864c2d` (WIP descriptor/state/AIR diagnostics),
  `8f9eb10` (A8xx screen scissor/VPC/raster state; v37–v38).
- MetalRenderTest facts (fresh tokens): compute writes 0x12345678; VS debug
  store works; FS debug store was 0 in all tests up to v36; after v37/v38
  the system UI reaches FS and then hangs backboardd's fences, so the
  previously unpoked part of the stack is the **real-UI state** (textures /
  samplers / varyings / vertex-buffer descriptors), not the simple FS.
- Priority next fixes: port **A8xx texture/sampler descriptor layout**
  (A8XX_TEX_MEMOBJ fields; NativeMetal's `nm_a740_pack_texture_descriptor_ex`
  and sampler packer are still A7xx), then examine A8xx varying/VFD state and
  the backboardd fence timeout.  The texture pending render target is likely
  chosen from system IOSurfaces; UBWC6 handling remains disabled as before.
- Evidence: `nm-build/evidence/nativemetal-840-metalrender/` has v29–v36
  reports, v28 diag, MetalRenderTest sources and build logs;
  `/tmp/nm-metal-report-v37*.txt` were stale (**do not use**) because DVT
  launch failed; v38 fresh reports are also blocked by SpringBoard.
- Test-app notes: `build-state/metalrender-test/main.swift` now has the
  early-run main path, explicit viewport/scissor/writeMask/cull, debug VS
  buffer write (`vsdbg`), FS buffer write (`fsdbg`) and point test.  The
  current test app IPAs are archived under
  `nm-build/evidence/nativemetal-840-metalrender/`.

## v39: A8xx texture + sampler descriptor packers (still backboardd CP hang)

- Copied Mesa's generated `a8xx_enums.xml.h` and `a8xx_descriptors.xml.h`
  into `cpp/pm4-a740/third_party/mesa-registers/generated/` and included
  them in `descriptors_a740.cpp`.
- `nm_a740_pack_texture_descriptor_ex` now has an A840 branch for ordinary
  2D/array/cube textures: BASE_LO, BASE_HI/TYPE/DEPTH, WIDTH/HEIGHT/SAMPLES,
  FMT/SWAP/SWIZZLE (mapped A6xx→A8xx swizzle), TILE_MODE/TILE_ALL/SRGB,
  TEX_LINE_OFFSET/MIN_LINE_OFFSET/MIPLVLS, ARRAY_SLICE_OFFSET, MIN_LOD_CLAMP,
  and A8xx UBWC FLAG/FLAG_BUFFER fields.  Legacy A7xx layout still handles
  YCbCr 2-plane and typed texture-buffer paths (both unported for A8xx).
- `nm_a740_pack_sampler_descriptor` has an A840 branch using
  A8XX_TEX_SAMP_0/1/2: XY_MAG/MIN, WRAP_S/T/R, LOD_BIAS, ANISO,
  MIPFILTER_LINEAR_NEAR / MIPMAPING_DIS, MIN/MAX_LOD, COMPARE_FUNC,
  UNNORM_COORDS, CHROMA_LINEAR (moved to d1), FASTBORDERCOLOR/EN.
  Commit `0e386bb`.
- Result v39 (`images/appsync-273-nativemetal-840-v39/boot.img`, sha256
  `f78b2c58b1e0d851a58cce3cf1ab4fe3fe1869a75aeafc2aa09367a8de9c0575`,
  plugin CDHash `ca0a035d9ad7121e6cc611fdf20e7cfe17f822d5`): **not fixed**.
  DVT screenshot/launch still hang.  Capture v39-1 has:
  - `[44.062] [PUGPU] WATCH: SMMU fault fsr 00000400 far 00010402a3c4b963
    fsynr0 0000003c`
  - `[54.063] [PUGPU] HANG: ring timestamp 3, issued 4, rbbm 00ec1605
    int0 0 cp int 0 rptr 268 wptr 299`
  - `HANG ... BR IB1 base 0x101200040 ... init 0x46c`,
    `BR IB2 base 0x101201200 ... init 0xd2`, walk `1132 dwords read,
    6 IB calls, 0 draw state groups, 0 in no buffer` (six calls at IB1
    +574,+664,+754,+844,+934,+1024 all to IB2 101201200+210).
  - v38 had the same pattern with far `0x10602a3c5b963`; this is a real
    backboardd CP/SMMU failure, not just a fence timeout.
- Next: inspect why backboardd's IB1/IB2 (0x101201200) faults/hangs; check
  A8xx UBWC6 versus the still-A740 UBWC4 layout, typed texture-buffer and
  YCbCr branches, sampler/edge formats, and VPC varying + VFD state for
  real UI shaders.  A minimal no-texture/no-varying MetalRenderTest still
  cannot be launched because SpringBoard/backboardd hangs first.
- Evidence: `nm-build/evidence/nativemetal-840-metalrender/v39-1-console-wuji.txt`.

### v39 CP HANG packet decode (round 28 follow-up)

Decoding the Wuji HANG dump with NativeMetal's `pm4_pkt7_hdr` (opcode bits
16..22, count bits 0..14, parity at bit 15) identifies the actual blocked
operation:

- IB1 tail: `70970001` = `CP_THREAD_CONTROL` (payload 1), `70dc800a` =
  `CP_CONTEXT_REG_BUNCH` (10 register pairs), `70380007` =
  `CP_DRAW_INDX_OFFSET` (7 words).
- **IB2 `0x101201200` ends with `70380007` = CP_DRAW_INDX_OFFSET** at IB2
  offset +202; payload: word0 `0x00000404`, instance_count=1,
  index_count=6, first_idx=0, index_va=0x1ffea03c0 (hi=1),
  max_indices=6.  So the CP stops on a real **indexed draw** (6 indices,
  1 instance), not on a malformed IB or state marker.
- The immediately preceding words are state loads (`CP_LOAD_STATE6_GEOM`
  opcode 50 count 5; PKT4 writes to registers including 0xab0a/0xab0c/0xa0d0/
  0xa010, and `SP_UPDATE_CNTL` 0xab1f = 0) plus a `CP_DRAW_INDX_OFFSET`.
- This means our minimal non-indexed/no-varyings test did not exercise the
  failing path.  Next diagnostics should focus on **indexed draw / VFD
  vertex+index fetch**, real UI **varying (VPC)**, and **UBWC6 texture**
  descriptors (the A840 path still uses the A740 UBWC4 validator/layout;
  ObjC only disables heap UBWC/tiled/scanout, imported IOSurfaces can
  still be UBWC).  The separate SMMU fault `far 0x10402a3c4b963` likely
  comes from a malformed vertex/texture fetch address; correlate it with
  the same draw before changing more shader-control bits.

## Round 29: v40–v42 (coherence / vis-cull / UBWC-disable ruled out)

- **v40** = v39 + boot args `pandora_gpu_flushall=1
  wuji-gpu-flush-dirty=0` (args 1012 B).  Same SMMU fault
  `far 0x10402a3c4b963`, same CP HANG at ring timestamp 3 / issued 4 /
  rptr 268 / wptr 299, fence 4 timeout.  CPU→GPU cache visibility is not
  the cause (full flush did not change anything).
- **v41** = v39 + A840 `VIS_CULL=USE_VISIBILITY` (reverted the v33
  IGNORE_VISIBILITY override at 4 draw sites).  Same far/HANG.  So the
  visibility-cull override is not the cause and Mesa's default
  USE_VISIBILITY is restored for A840.
- **v42** = v41 + A840 init sets `NATIVE_METAL_DISABLE_UBWC=1`,
  `NATIVE_METAL_DISABLE_SHARED_RT_UBWC=1`, `NATIVE_METAL_DISABLE_3D_UBWC=1`,
  `NATIVE_METAL_DISABLE_D32FS8_UBWC=1`, `NATIVE_METAL_DISABLE_DEPTH_ARRAY_UBWC=1`
  (overwrite=0).  Identical far/HANG.  So heap/owned layout switches do
  not reach the failing textures; imported UBWC6 (or another texture/
  sampler/VPC field) remains.
- IB2 raw-word decode also gave concrete VFD state:
  `VFD_VERTEX_BUFFER(0)` base `0x1ffea0300`, size `0x3fd00`, stride `0x30`;
  three fetch instructions: float4 @0, float2 @16, half4 @32, all
  `_float=1`, `unk30=1`, swap 0; index size U16, index_va
  `0x1ffea03c0`, index_count 6.  `tu6_format_vtx` has no A8xx branch
  and `tu6_emit_vertex_input` uses the same A6XX VFD fetch fields, so the
  basic VFD layout looks correct.  The fault is more likely in the
  texture/UBWC/sampler or VPC/varying state touched by the same draw.
- Images: v40-flushall sha256
  `698040a83ff81e241b23dd2fafb5c5ddb70a2ddc0d8578fa6f9071cb55136751`;
  v41 sha256 `4b92eb0642b5ca95ebc54933c09d711268d7d81770b6a0c7bf4dec0e1ebfcc03`
  (CDHash `fc6966cfbb056b1782ea67c513132facaa12207d`); v42 sha256
  `b10cfb4146db65e80f37ca356e097926314ce4734b91a0664c6626c562e1a0c2`
  (CDHash `3ee4fad7b65f705e53f416cd26d0be283bc8761d`).
- Next: verify A8xx texture fields against Mesa (especially
  ARRAY_SLICE_OFFSET/units, pitchalign, UBWC6 vs UBWC4), instrument the
  descriptor path for backboardd's failing draw, and implement a real
  A8xx UBWC6 layout if imports still use UBWC6.  Evidence:
  `v40-flushall-1-console-wuji.txt`, `v41-1-console-wuji.txt`,
  `v42-1-console-wuji.txt` under `nm-build/evidence/nativemetal-840-metalrender/`.

## Round 30/31: v43–v49 diagnostics (syslog texture/sampler/FS state)

`idevicesyslog -u <udid>` works on Wuji, and AFC exposes the media root
(`/DCIM`, `/PublicStaging`, ...).  NativeMetal's A840 texture packer now
emits bounded diagnostics to syslog and
`/private/var/mobile/Media/DCIM/nm-a8tex.log`.  The first backboardd
texture before the CP HANG is:

```
NM-A8XX-TEX n=0 gpu=0x1ffdb0000 fmt=80 hwfmt=48 w=600 h=600
  ttype=1 hwtype=1 depth=1 mips=1 samples=0 stride=2560
  arr=1536000 arrparam=0 pa_rel=0 layout=0 ubwc=0 tiled63=0
  explicit=0 ycbcr=0 tile=0 swap=1 srgb=0
```

So it is a simple **600x600 BGRA8 linear 2D texture**, one layer/mip,
stride 2560.  v42's global UBWC disable therefore really makes the
observed UI textures linear; UBWC6 is not required for this first draw.
Sampler diagnostics for backboardd show four sane samplers, e.g.:

```
NM-A8XX-SAMP n=1 minf=0 magf=0 mipf=0 mip_linear=0 mip_none=1
  aniso=0 addr=0/0/0 compare=0/7 unnorm=0 border=0 chroma=0
  minlod=0 maxlod=0 bias=0 fastbc=0
```

and n=2 (min/mag linear), n=3 (compare function 0), both mip_none=1,
min/max LOD 0.  All A8xx sampler fields under our control look correct
for these values.  The default UBO packer matches Mesa's A6XX_UBO_0/1
layout (A8xx UBO is unchanged), and `__SP_GFX_BINDLESS_BASE_DESCRIPTOR`
uses the `CHIP >= A7XX` branch for A8xx (same base registers).

Additional experiments/observations:

- **v47** set the two remaining Mesa A8xx settings:
  `GRAS_VRS_CONFIG(combiner_clamp_mode=FSR_COMBINER_CLAMP_16_SAMP)` and
  `RB_DEPTH_CNTL.o_depth_01_clamp_en=true` for A840.  No change: far
  `0x10602a3c5b962`, same HANG at ring timestamp 3 / issued 4 /
  rptr 268 / wptr 299, same fence 4 timeout.
- **v48 FS diagnostics** (from syslog, backboardd):
  `NM-A840-FS fs_va=0x1fff80100 fs_instrlen=1 vs_va=0x1fff80000
  vs_instrlen=1 fs_flags=0x6 fs_full_regs=1 link=1 link_flags=0x401
  pixlod=0 fullquad=0 vary=1 fs_ts=1 constlen=0`, and the next FS:
  `fs_va=0x1fff80300 vs_va=0x1fff80200 fs_instrlen=1 vs_instrlen=2
  fs_full_regs=2 link_flags=0x411 pixlod=1 fullquad=0 vary=1 fs_ts=1
  constlen=4`.  Shader VAs are valid GPU VAs (0x1fff8xxxx), FS
  instruction length/threadsize/varying flags are non-zero; the first
  texture-sampling FS has pixel-LOD enabled and 4 vec4 constants.  FS
  instruction fetch is therefore not the faulting access.
- **v49** set `NATIVE_METAL_BINDLESS_UPD_ALL=1` for A840 (force
  `SP_UPDATE_CNTL.gfx_bindless=0xFF` on every graphics bindless update).
  No change: far `0x10402a3c4b962`, same HANG.  Dirty-mask omissions are
  not the cause.
- VFD state from the HANG IB2 is sane (vertex buffer base 0x1ffea0300,
  size 0x3fd00, stride 0x30, attrs float4/float2/half4 at 0/16/32,
  U16 index at 0x1ffea03c0, count 6).
- The failing address is not aligned like any of the logged texture,
  sampler, vertex/index or shader VAs; it varies slightly per build
  (`0x10402a3c4b962`, `0x10602a3c5b962`, ...), which suggests a
  malformed field/fetch not covered by the above checks.  Remaining
  suspects are VPC varying/output state for real FS inputs, GMEM-path
  CP ordering (A8xx `CP_SET_MARKER.USES_GMEM`, indirect waits), or a
  subtle A8xx texture/constant field semantics not visible in Mesa's
  builder (the descriptors/values themselves match).
- Images: v47 sha256
  `199035b0a7fa6ffe4046235fac19a2fcf7736610d486c2f98e113cb8774b4659`
  (CDHash `865a2b02...`); v48 sha256
  `048856e447b71f5519019a8f6a6e6d786a6ddcedbca086ae4b3861812832c4ac`
  (CDHash `d10339cc...`); v49 sha256
  `b68fbc9ead06abb3fd234262afcdab95d1c55ba47ba5b170de427fbb91e1d9e9`
  (CDHash `d61e954b...`).
- Evidence: `v47-1-console-wuji.txt`, `v48-1-console-wuji.txt`,
  `v49-1-console-wuji.txt`, `/tmp/nm-v45-syslog.txt` →
  `nm-build/evidence/nativemetal-840-metalrender/` and the associated
  v47/v48/v49 build logs.  The diagnostic code is WIP and should be
  guarded/removed once the bring-up is done.

## Round 31: v50 force SYSMEM for A840 backboardd

- v50 sets `NATIVE_METAL_FORCE_SYSMEM=1` and
  `NATIVE_METAL_PREFER_SYSMEM_1X=1` in the A840 device init
  (overwrite=0).  The previous MetalRenderTest already forced SYSMEM,
  while backboardd by default used GMEM; this tested whether a GMEM-only
  CP/binning issue was blocking SpringBoard.
- DVT screenshot/launch still hang.  v50-1 console:
  `SMMU fault far 0x10402a3c4b962` (unchanged), and HANG
  `ring timestamp 3, issued 4, rbbm 00ec1205 int0 0 cp int 0
  rptr 272 rptr bv 272 wptr 299`, fence 4 timeout.  Compared with v49
  (`rbbm 00ec1605, rptr 268`), forcing SYSMEM changes the draw/ring
  packet shape slightly, but the same fault and missing completion remain.
  So GMEM is not the sole cause.
- Image: v50 sha256
  `76d884eab31111c98d22a70c52c7b57d3d36b6cb7cb0f7287d647022220ee243`,
  CDHash `fc0ab3cf375c7cb1426b6e7daf348d4c4785f8d8`.
- Evidence: `v50-1-console-wuji.txt`, `build-native-metal-840-v50.log`.

## Round 32: v51 UBO diagnostic

- Added `NM-A8XX-UBO` logging inside `nm_a740_pack_ubo_descriptor` (first
  128 calls/process): gpu_va, size, vec4 count, descriptor dwords.
- Boot v51 and captured syslog: **zero `NM-A8XX-UBO` lines** from
  backboardd; only one texture and three samplers were packed.  The
  `constlen=4` FS from v48 uses inline/shader constants, not a UBO
  descriptor through this packer.  UBO base/descriptor is therefore not
  the faulting read.
- v51 image sha256
  `b9c6d73e7e19ef07b7466c1042bf5c5858db347a05d811add23946130852d7ab`
  (CDHash `36d899ae8e5c55300829184c8244230e815bfdec`); console still
  `SMMU fault far 0x10402a3c4b963`, HANG `rbbm 00ec1205 rptr 272
  wptr 299`, fence 4 timeout.  v50's SYSMEM override changed the ring
  shape (rptr 272 vs 268 / rbbm 1205 vs 1605) but not the fault.
- With texture/sampler/VFD/UBO/FS-VA/bindless-update/GMEM/SYSMEM all ruled
  out at the state level, the remaining unresolved work is the actual
  SMMU fetch source (VPC/FS input state or an A8xx field semantic not
  captured by Mesa's descriptor builder), and the whole UI bring-up +
  third-party App/4:3 work is still open.

## Round 33–46: v52–v73 — A8xx VPC, PSO SDS and full UI

### Correct the SMMU attribution

- The `43.9 s` SMMU fault (`far 0x10402a3c4b963` / `0x10602…`) occurs
  **before any PUGPU client opens**: backboardd opens client 0 at
  `45.1 s`. It is a boot/kernel-time fault, not backboardd's texture
  fetch, and is not the cause of the backboardd `fence 4` HANG.
- Backboardd's HANG is a pure CP/GPU draw hang with **no backboardd SMMU
  fault** and `cp int 0`. Later, once the UI runs, iconservicesagent gets
  a separate UCHE page fault (`far 0`) at ~74 s; that is a residual issue
  described below, not the old boot fault.

### v52–v64: A8xx state fixes found while chasing the FS draw

- **VPC varying registers moved on A8xx**: `VPC_VARYING_INTERP_MODE` is
  `0x9240..0x9247` and `VPC_VARYING_REPLACE_MODE` is `0x9248..0x924f`
  (A6/A7 were `0x9200`/`0x9208`), and
  `VPC_VARYING_LM_TRANSFER_CNTL_DISABLE` moved to `0x9252`. NativeMetal
  now uses the `A8XX` pack helpers for all three.
- **A7-only VPC `_V2` registers collide with A8xx registers**:
  `VPC_RAST_STREAM_CNTL_V2` (`0x9317`) overwrote A8xx
  `VPC_POS_BUF_GMEM_BASE`; `VPC_VS_SIV_CNTL_V2` (`0x9314`) overlaps
  A8xx `VPC_ATTR_BUF_GMEM_SIZE`. All three `_V2` emissions are skipped on
  A840 (the A8xx non-`_V2` variants are already emitted).
- **CP_SET_MARKER** on A8xx uses a 7-bit MODE and `USES_GMEM` bit `0x80`
  (A6/A7: 4-bit MODE, `0x10`). `gmem_a740.cpp` now uses the A8XX fields
  when `writer.is_a840()`.
- **A8xx TPL1 raw magic**: `TPL1_PS_ROTATION_CNTL` must be `4`, not `0`
  (Mesa `a8xx_base_raw_magic_regs`). Set only on A840 in
  `ib_writer.cpp` static_ctx.
- **A8xx GMEM/bin state**: added `TPL1_BIN_SIZE`, `TPL1_A2D_BIN_SIZE`,
  `SP_BIN_SIZE`, `RB_MRT_GMEM_DIMENSION_REG[0..7]`,
  `RB_DEPTH/STENCIL_GMEM_DIMENSION` at all four GRAS_SC_BIN_CNTL /
  RB_CNTL sites (GMEM binning, GMEM tile, and both SYSMEM paths).
- v63 briefly added four A740-only raw magic registers
  (`RB_CCU_DBG_ECO_CNTL`, `RB_UNKNOWN_8E79`, `VPC_DBG_ECO_CNTL`,
  `UCHE_UNKNOWN_0E12`); on A8xx these raised `cp int 0x30000`. They are
  not part of `a8xx_base_raw_magic_regs` and were reverted in v64.
- **FS state inspection**: forced AIR early preamble (v66) and forcing
  all FS draws to the first trivial FS (v67) did not remove the hang.
  The fixed backboardd shaders are `fixed_frag_lph_cph` (first FS:
  `bary.f`, no texture) and the sampling variant; both compile for
  `reflChip=0x44050a31`. Logged FS state agreed with Mesa:
  `ij_regid = 252,252,252,252,0,252,252` (linear barycentric only),
  `GRAS_CL_INTERP_CNTL=0x8`, `RB_INTERP_CNTL=0x408`, `sysval=2`,
  `fs_half_regs=0`, `varmask=0xf`/`0x3`.

### v65–v73: PSO SDS is the blocker; inline state fixes the port

- With SDS enabled, backboardd's dynamic pipeline-state pass reached FS
  state but never reached the VPC LM/INTERP/REPLACE tail (which is
  emitted only on the immutable/inline path). The PSO SDS path was
  therefore leaving VPC varying state out of the A8xx draw.
- Setting `NM_DISABLE_SDS=1` in the A840 device init makes the emitter
  fall back to the inline wrapper. v71 immediately produced:

  `NM-A840-VPC vs=0xff080c ps=0xff01ff08 interp0=0x0 repl0=0x0 lm0=0xffffff0c nonpos=8 stride=12 posloc=8`

  (and a second pipeline with `nonpos=4`, `stride=8`), and the DVT
  screenshot succeeded. Removing the v67 FS shader substitution (v72)
  then rendered the real wallpaper/UI; v73 repeated the clean result
  after removing the diagnostic logs and the 10 s init delay.
- Keep `NM_DISABLE_SDS=1` for A840 for now. This is a functional
  bring-up fallback, not a performance-final configuration; the SDS
  path still needs to be ported/validated for A8xx.

### v73 clean verification

- Image `images/appsync-273-nativemetal-840-v73/boot.img`, sha256
  `618fefe58b16d51cba0028079601f62b39377030d5d8dd45e87176b33b386c7c`,
  plugin CDHash `ec8e00ece90d543c50e06fdcf5585b55ac0331c3`.
- No `PUGPU HANG` and no fence timeout in the v73 console.
- DVT screenshot succeeds; the UI shows the real lock screen/wallpaper.
  `MetalRenderTest` (token `72944CED-F7F5-4545-8D0E-BBB9FE5EA053`) reports
  `render status=4`, `vsdbg=0x11111111`, `fsdbg=0x22222222`,
  `center BGRA=ff 00 00 ff`, `corner BGRA=04 00 00 ff`,
  `pointfsdbg=0x22222222`, and compute `0x12345678`.
- Settings opens and renders as a system app. Chrome and UU Remote open
  and render in 4:3 compatibility windows (1600×2120 content with
  top/bottom black bars). WeChat 8.0.81 crashes in its own UI
  initialization: `EXC_BAD_ACCESS at 0x0` in
  `UIKitCore -[UINavigationController initWithRootViewController:]`;
  the identical stack is present in the device's 2026-12-21 and
  2026-12-22 WeChat crash reports, so this is a pre-existing WeChat/iOS
  27.3 compatibility crash, not a NativeMetal GPU bug.

### Known residual issues

- `iconservicesagent` still gets a UCHE page fault (`fsr 80000402`,
  `far 0`) at ~74 s and logs “Flattened representation is seemingly a
  fully transparent image”; many third-party home-screen icons remain
  `Waiting...`. No GPU HANG/fence timeout results. This is the next
  iconservicesagent texture/descriptor investigation; it does not block
  Settings/Chrome/UU/MetalRenderTest.
- A840 currently runs with the existing **UBWC disabled** linear
  fallback, **PSO SDS disabled**, and AIR early preamble disabled.
  These are functional bring-up settings; A840 UBWC6/pso-SDS/perf
  tuning are not complete.
- Evidence: `v73-screen.png`, `v73-metal-report.txt`,
  `v73-settings.png`, `v73-chrome.png`, `v73-uu.png`,
  `v72-screen.png`, `v72-metal-report.txt`,
  `v73-1-console-wuji.txt`, `v73-2-console-wuji.txt` and the v73 build
  log under `nm-build/evidence/nativemetal-840-metalrender/`.

### v74 main-line verification

- Merged NativeMetal `main` (origin/main `b41ac01` + the A840 v73 feature
  merge, final `2ea0ae4`), XnuPrelink `main` (`1829eb1`, keeping both the
  24C69 and V57AP fixtures), and UniXNU `main` (`71e41da`) with no
  unresolved conflicts.
- Built v74 from NativeMetal `2ea0ae4` (CDHash
  `8e3e4d55c826af2a9e285ba9b78c7726c82d7d88`) and booted
  `images/appsync-273-nativemetal-840-v74/boot.img` (sha256
  `be52025125eca0d5158adea42e3ffe5da94074e786b8850943023416d232a073`).
- DVT screenshot succeeds. `MetalRenderTest` token
  `076DB83A-055D-4615-8535-4B8443FBA8F6`: `render status=4`,
  `vsdbg=0x11111111`, `fsdbg=0x22222222`, center `ff 00 00 ff`,
  corner `04 00 00 ff`, pointfsdbg `0x22222222`, compute `0x12345678`.
- Evidence: `v74-screen.png`, `v74-metal-report.txt`,
  `build-native-metal-840-v74.log`; `v74-1-console-wuji.txt` shows
  no `PUGPU HANG` and no fence timeout.
