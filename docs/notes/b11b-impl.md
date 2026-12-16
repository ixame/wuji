# b11b implementation: USB pairing + AppSync (install apps from the Mac)

Worktree ~/code/unixnu/wuji-appsync (branch wuji/appsync, base 02b6013 = b10), uncommitted. wuji-align not touched.
No boot, no flash, no commit, no push. Plan: b11-check.md step 3 (pairing first, install second; no Shut Down step).

## What was ported from where

| piece | source | change |
|---|---|---|
| kernel runtime mounts | UniXNU-sheng 639d6a0 `patches/xnu-12377/sheng-appsync-runtime.patch` | verbatim except the gate `wuji-f & 0x20000000` (reuses the `wuji_features` value 0071 parses) instead of `appsync == 1`; context after 0071's `[bluetooth-runtime]` printf, as in sheng |
| kernel user trust | UniXNU-sheng 639d6a0 `sheng-appsync-user-trust.patch` (newer than aston b8832d7's copy, which lacks the exec platform-clear hunk) | verbatim except the 4 gate sites (appsync_trust.inc x2, kern_exec.c, ubc_subr.c) read `wuji-f & 0x20000000` |
| userspace | UniXNU 46e7331 `scripts/appsync/` (AppSync Unified 235aca6 port, GPLv3): build.py, signer.py (ldid/OpenSSL/libplist pinned by SHA-256), AppSync.m, Signing.m, BacklightMode.m, appinst.m | run unchanged; pins of the four 24A446 executables matched |
| staging | UniXNU `scripts/build-boot-runtime.py` 465-481 + 560-583 (payload.runtime.appsync path) | run by hand on wuji's addon by the new `scripts/stage-appsync-runtime.py` (twin of stage-bluetooth-runtime.py) |

## Files changed (wuji-appsync)

- `patches/xnu-12377/0075-sheng-appsync-runtime.patch` (new), `0076-sheng-appsync-user-trust.patch` (new), `series` (+0075, +0076 after 0073)
- `scripts/stage-appsync-runtime.py` (new): build.py -> addon-add-dir.py (appsync/{lib,libexec,helper,coreservices}) -> addon_hashes with
  the report's system_executables -> trust-append-module.py for missing CDHashes; checks: NGPUADD2 + 64 MiB cap, every trust module
  parses (DarwinBoot rules), entries outside appsync/ unchanged, appsync/ entries byte-equal the built files, the 7 owner CDHashes
  survive the addon round trip, no private Wi-Fi inputs, IN must not already hold appsync/.
- `package/WujiUsbXdci.h`: `#define WUJI_F_APPSYNC 0x20000000u` (documentation; the patches use the literal, as 0071 does)
- `board.toml`: `wuji-f=0x25a201ae`, `wuji-autoreset=900` (992/1000 bytes), comment block; `[payload.runtime] appsync = true` (table
  stays `enabled = false`, documented like the BT keys)
- `porting.toml`: bit 0x20000000 in the feature-gate entry (+ reserved 0x800000/0x400000/0x10000000, 0x8000000 free); new `appsync` area.
  `porting-record.py check --device .` -> 17 areas OK.

Not in git (scratch): addon `scratchpad/addon14` (= addon13 + AppSync, 40,347,720 B, 153 files, trust 6 -> 7 modules, 7 hashes appended),
test app `scratchpad/wujicheck/` (main.swift, build.sh -> WujiCheck.ipa, unsigned arm64, bundle id org.wuji.check).

## wuji-f 0x25a201ae, bit by bit (porting.toml l.47, package/*.h)

0x2 Wi-Fi, 0x4 audio, 0x8 display 120, 0x20 standby, 0x80 Bluetooth, **0x100 XDCI (on)**, 0x20000 Wi-Fi stack, 0x200000 DPU panel 120,
0x800000 (b11a thermal; **no reader in this tree**, inert), 0x1000000 speakers, 0x4000000 audio 32-bit slots, **0x20000000 AppSync**.
Off: **0x1 USB console** (excludes 0x100), 0x400000 (b11a retention), 0x200/0x800/0x1000 XDCI sub-options, 0x10000000 mic.
Equals b10 0x52200af ^ 0x101 | 0x800000 | 0x20000000. Fallbacks: AppSync off 0x05a201ae; console back with AppSync 0x25a200af.

## Host checks

- `git apply`: fresh `git clone --shared` of UniXNU/out/feeds/xnu-3199e8bc at ac9718f; the last build's xnu-patches.list with
  wuji-align -> wuji-appsync, minus b11a's 0074/0077, plus 0075/0076 = **151/151 applied**; device order = pre-os-series + series;
  result byte-identical to the compiled files; 0076 reverse-checks. (scratchpad/b11b-full.list)
- Compile (kernel's own .o.json recipes, patched headers first): kern_exec.c rc 0 (15 warnings, same set as the base), ubc_subr.c rc 0
  (3 = base), kern_trustcache.c rc 0 (2 = base); `appsync_trust_user_code` compiled in its non-SPTM branch (kalloc type views present).
  Growth: kern_exec __text +604, __cstring +546, __TEXT,__const +308; ubc_subr __text +320, __cstring +7; kern_trustcache __text +1104,
  __cstring +125. WujiUsbXdci.cpp (header change) rc 0, -Werror.
- board.toml / porting.toml parse (python3.12 tomllib); kernel_args 992 bytes.
- Staging: build.py accepted all four pins (installd 5c80de34.., backboardd fbba7fd2.., helper 154bb529.., SpringBoard 85dfb1b3..),
  entitlements and identifiers preserved; signer sources fetched with curl after a Python TLS EOF (SHA-256 equal to the pins).

## Build

- package27.sh with WUJI_GPU_ADDON=scratchpad/addon14: `seed: device`; patches 150/151 = 0075/0076 applied; kernel args end
  `wuji-autoreset=900 ... wuji-f=0x25a201ae`; fix-wuji-prelink slots as every earlier build (sandbox 1, tmpfs 0, apfs 28); log
  scratchpad/b11b-build.log.
- First run failed: "the payload files take 132 MiB; raise size_mib (now 128)". **board.toml [payload] size_mib 128 -> 144** (sheng: 176
  with AppSync; porting.toml packaging entry updated). The image is therefore ~17 MB bigger than b10's (~135 MB):
  boot.img 152,268,800 B, payload 150,994,944 B. Risk: first wuji image above 136 MB through fastboot boot / the RAM disk; if fastboot
  refuses it or UEFI fails to load the payload, that is the cause (go back to 128 with a smaller addon).
- **~/code/unixnu/images/apfs-134-appsync/boot.img** sha256 7a3c0be1d7a2b52dd7c896839591b6e46d0d0e6bc968f306ab976985a06aba7f
  (kernel.macho 03eeda09...). Kernel contains the `[appsync-runtime]` / `[appsync-trust]` strings.

## Mac-side steps (user)

Tool: **ideviceinstaller** (libimobiledevice; installed now via Homebrew, 1.2.0 at /opt/homebrew/bin). It is sheng's device-verified
path (`ideviceinstaller -i <unsigned, decrypted arm64 IPA>`). Not chosen: `xcrun devicectl` (needs CoreDevice/RemoteXPC tunnel and a
developer disk image, not available here), Finder / Apple Configurator (expect Apple-signed packages and an Apple-managed device).

0. Before: cable in the bottom USB-C port. Run the normal cycle with a long limit so Android comes back after the 900 s reset:
   `cd ~/code/unixnu/wuji-appsync && scripts/wuji-cycle.sh ~/code/unixnu/images/apfs-134-appsync/boot.img 1300`
   (no CDC console this boot: the cycle reads the UFS log afterwards; it does not need the console).
1. When the Home Screen is up (~60-90 s), in a second Terminal:
   ```
   idevice_id -l                       # one UDID = the tablet (Apple USB 05ac:12ab)
   ideviceinfo -s                      # answers unpaired (ProductVersion 27.0.1)
   idevicesyslog > ~/code/unixnu/captures/b11b-syslog.txt &
   idevicepair pair                    # tap "Trust" on the tablet, then rerun if it said "please accept"
   idevicepair validate                # SUCCESS
   ideviceinfo -k BuildVersion         # 24A446
   ```
2. Install (after pairing passes):
   ```
   ideviceinstaller install <scratchpad>/wujicheck/WujiCheck.ipa
   ideviceinstaller list               # org.wuji.check, "1.0", "WujiCheck"
   ```
   (1.2.0 syntax: `install PATH` / `list`; older builds use `-i PATH` / `-l`.)
3. Tap the WujiCheck icon on the Home Screen; leave it open > 60 s (it prints `[WujiCheck] alive ...` every 5 s).
4. Optional: any own unsigned/fakesigned, decrypted arm64 IPA the same way. App Store (FairPlay) IPAs will not run.
5. Do not use Settings > Shut Down (it resets to Android by design). Stop idevicesyslog after the tablet resets (900 s).

## Expected log lines

Kernel (console.txt from UFS):
1. `wuji xdci: start (wuji-f 0x25a201ae)` ... identity on, interrupt 165 attached (apfs-104 sequence, ~36-42 s).
2. `[bluetooth-runtime] library=5/0 executables=5/0`, then `[appsync-runtime] installd=5/0 helper=5/0 SpringBoard=5/0` and
   `[appsync-runtime] library=5/0` (the library line prints last).
3. At install/launch: `[appsync-trust] loaded user code /private/var/containers/Bundle/Application/<UUID>/WujiCheck.app/WujiCheck`.
   Never `[appsync-trust] registration failed`.
Unified log (b11b-syslog.txt):
4. installd: `[UniXNU AppSync] installation adapter active (all user bundles)`; SpringBoard: `[UniXNU AppSync] FrontBoard adapter active
   (all user bundles)`; backboardd: `[UniXNU backlight] physical brightness control selected`.
5. installd at install: the repair path (`Signing.m`; the unsigned bundle is re-signed ad hoc, then validated again).
6. WujiCheck: `[WujiCheck] launched pid N`, then `[WujiCheck] alive uptime ... thermal 0 battery ...` every 5 s.

## Pass / fail

| check | pass | fail -> next |
|---|---|---|
| boot | Home Screen, runs to `wuji-autoreset: timeout at 900 s` | SpringBoard crash loop (0018 `wuji-crash:` lines for SpringBoard/backboardd/installd) -> clear 0x20000000 (0x05a201ae), keep USB |
| mounts | all four 5/0 | library != 5/0: nothing else mounts (originals stay) = AppSync inactive, no harm; check addon install counters |
| pairing | `ideviceinfo -s` answers, Trust prompt, `validate` SUCCESS, BuildVersion 24A446 | no 05ac:12ab: `wuji xdci` lines; first 0x100 boot next to Wi-Fi/BT/audio -> retry with 0x05a201ae... then bisect Wi-Fi |
| adapters | the three `[UniXNU ...] active/selected` lines | `ABI mismatch; inactive` = fail (pins say it should not happen) |
| install | `Install: Complete`, listed by `list`, icon on Home Screen | error text from ideviceinstaller + installd lines in syslog |
| launch | WujiCheck opens, `alive` lines for > 60 s, `[appsync-trust] loaded user code` | `registration failed` / EXC_GUARD / SIGBUS in syslog |
| regressions | Wi-Fi scans, BT, lock sound at 260 s, brightness slider, Home Screen as fast as b10 | regression only with this image -> clear 0x20000000 first, then 0x100 |
| persistence (later boot) | with 0x25a200af (console) the app is still installed and launches | |

## Self-review

- **SpringBoard crash-loop risk.** The libexec/helper/coreservices unions mount only if the library union reports 5/0, so a broken
  addon leaves the originals. All 7 owner CDHashes are in the trust bundle (checked after the addon round trip). Remaining risk is the
  owner-signed SpringBoard/backboardd/installd themselves (Foundation re-export adapter, build.py's design) - identical bytes to what
  sheng boots, inputs pinned. SpringBoard's copy sits in /private/var/ngpu/appsync/coreservices/SpringBoard.app, i.e. under /var and in
  a .app: if a cs blob is added on the Data vnode, `appsync_trust_user_code` finds it already in the trust cache (query hit, no new
  module), and if exec's vn_getpath ever returned that path the platform bit would be cleared for SpringBoard. sheng has the identical
  layout and runs (device evidence f188b857), and wuji uses the same bindfs mount code (UniXNU zzy-native-gpu-addon-mount), so this is
  accepted; watch for SpringBoard EXC_GUARD lines. Escape hatch: clear 0x20000000 (no rebuild).
- **installd.** The hook only changes MICodeSigningVerifier for bundles under /private/var or /var with a .app component, restores
  its options on every exit, and repairs (ldid in-process, no fork) only after the native verifier rejected the bundle. System installs
  are untouched. A failed repair is an install error, not a crash. Memory: ldid maps files (sheng's fix for installd's jetsam limit).
- **Trust cache / AMFI scope.** Registration happens only for vnodes whose path is under /private/var/ or /var/, inside a `*.app`
  directory, without `/../` or `/./`; the CDHash is the one cs_blob_init_validated computed (never user-supplied); no user API.
  Apple code outside /var is unaffected; VM page hashes and AMFI still run; limit 65536 modules per boot. Side effects to know:
  (a) Apple's removable system apps installed on Data (Weather, Notes, ... from owner-staged-apps) are also .app under /var, so they
  get registered if not already trusted and have their platform bit cleared at exec - same as sheng; (b) a registration failure for such
  a path rejects the mapping (EACCES) - only on allocation failure or the 65536 cap; (c) trust_cache_rt_storage is no longer
  SECURITY_READ_ONLY_LATE (needed for late modules). Without the bit nothing changes (all four sites gate).
- **USB + Wi-Fi + BT + audio coexistence.** XDCI programs only SMMU bank 4 of stream 0x40 (in place, the bootloader's S2CR) and checks no
  other SMR uses that bank; Wi-Fi uses its own PCIe stream/arena; audio/touch take AppsSmmuLock for their banks. XDCI's IRQ is INTID 165
  (SPI 133) via armcpu_spi_attach, distinct from the others; it makes no RPMh/TCS votes (power is inherited from ABL), so the apps-RSC
  budget is unchanged. BT is UART (no USB). The 0x1 console is off (WujiUsbXdci refuses both). Unproven: this is the first boot of 0x100
  with the full feature set (apfs-104 had 0x100 alone) - pair first, then install, to attribute a failure.
- **Unions.** /usr/lib gets BT then AppSync; /usr/libexec gets wifi-bin then AppSync - the same stack sheng runs. 0059 and
  BacklightMode.m both select the physical backlight; harmless together.
- **Size.** addon 40.3 MB of 64 MiB; the first boot writes ~6 MB more to /private/var/ngpu (addon install compares, then writes).
