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
