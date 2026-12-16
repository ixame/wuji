# b11 design: USB pairing + AppSync, thermal pressure to iPadOS, low-battery safe halt, microphone

Design only. Nothing in ~/code/unixnu/wuji-align was edited (b10 is uncommitted there and booting). No device access, no flash.
Inputs: gap-roadmap.md (batches B/C), perf-plan.md, perf-b1-impl.md, b10-impl.md, refs (UniXNU 46e7331, UniXNU-sheng 639d6a0,
pudding 6571dfc, aston b8832d7, data-a-live d2c7089), the 24A446 system image already mounted read-only at scratchpad/mnt-ncm, the wuji DT
(captures/wuji-gpu/wuji.dts), the Android vendor audio config (scratchpad/lnv/cfg), captures apfs-104 / apfs-131 / apfs-132.

---

## 0. 白话总结

1. **连 Mac + 装应用（侧载）**：USB 配对 apfs-104 已经通过，只是和 USB 串口控制台 (0x1) 抢同一个控制器，所以默认关着。侧载照官方 sheng 的做法：
   不是改 installd 文件本身，而是 UniXNU 的 AppSync 运行层（AppSync Unified 的移植 + 设备上用 ldid 重新签名 + 内核把用户应用的哈希登记进信任缓存）。
   4 个被替换的系统程序在我们这份 24A446 上的哈希和官方钉死的哈希**完全一致**，可以原样用。Mac 上用 `ideviceinstaller -i xxx.ipa` 安装。
2. **温控压力给 iPadOS**：反汇编了 iPadOS 27 自己的 thermalmonitord：J820AP 的配置打开了 `usesSMCSensorExchange`，它每秒从
   `AppleSMCSensorDispatcher` 读 `mTPL`，原样发成系统的"热压力等级"通知。sheng 给 macOS 写的同名服务（ThermalLevel.cpp）可以直接搬，
   **唯一要改的是数值单位**：iOS 用 0/10/20/30/40/50，macOS 用 0-4。输入用我们 wuji_cpu 现有的温度和门槛（95/105/112 °C）。
3. **低电量安全关机**：官方只做到"≤2% 报 AtCriticalLevel"，没有自动关机，而且 sheng 的 macOS 低电关机在卸载文件系统时 panic 过。
   iPadOS 上目前**没有关机处理函数**（PSCI 关机只在 macOS 下装），所以"设置 > 关机"大概率也关不掉。设计：先在 iPadOS 上装"只管关机"
   的处理函数，再加一个电量守卫：≤3% 或电压低 → 报临界 → 60 秒宽限 → 有序关机（失败则 40 秒后直接 PSCI 关机）。
4. **麦克风**：可行，而且比 sheng 简单：wuji 的麦克风是两颗数字麦克风直接接 TX 宏（DMIC0/DMIC1，经 CODEC_DMA TX-3），不经过
   WCD 编解码芯片和 SoundWire。官方音频插件已经有单声道输入流，我们的音频服务已经收到"开始录音"请求，只是没有采集。要补的是内核侧：
   两路供电 (L10B 1.8 V / L11B 1.2 V)、LPI 引脚、TX 宏的 DMIC 和抽取器、两张采集图。风险中等偏高（新的 LPASS 寄存器写入）。
5. **开机安排**：B11a 一次开机测 1+2+3（USB 模式，没有串口，用 idevicesyslog 和 UFS 日志看）；B11b 一次开机测 4，同时复测
   1-3（换回串口控制台，看装好的应用重启后还在）；B11c（可选）真实耗电到 3% 的关机测试。

---

## 1. wuji-f bit plan (command line 991/1000, no new arguments)

Readers checked by grep in wuji-align (package/, patches/xnu-12377/) and in the other worktrees (wuji, wuji-wifi):

| bit | wuji-align | other worktrees | b11 use |
|---|---|---|---|
| 0x20000000 | no reader | none | **WUJI_F_APPSYNC** (replaces sheng's `appsync=1`) |
| 0x00800000 | no reader | wuji-wifi WujiGpuPerf.h WUJI_F_GPU_NO_FAST (out-of-tree DCVS set) | **WUJI_F_THERMAL_LEVEL** |
| 0x00400000 | no reader | wuji-wifi WUJI_F_GPU_NO_SERIAL (same set) | **WUJI_F_POWER_GUARD** (iPadOS halt handler + armed low-battery halt) |
| 0x10000000 | no reader | wuji-wifi WUJI_F_GPU_DCVS (same set) | **WUJI_F_MIC** |
| 0x08000000 | no reader | wuji-wifi WUJI_F_GPU_NO_IRQ (same set) | keep for perf P6 core retention |

- Same precedent as b10 (0x1000000/0x40000000/0x80000000 were also wuji-wifi DCVS-set bits). Record in porting.toml line 47: if the kept
  realign-gpu DCVS patch is ever revived it must move to other bits.
- 0x10 is NOT free: WujiGpuPerf.h:7 says it belonged to that kept DCVS patch.
- After b11 the word is full. The next feature needs the C4 reclaim (0x200 XDCI_DRY, 0x1000 USB_AUDIT, 0x10000 WIFI_SURVEY are read-only
  investigation bits) or a second word.
- Values (from b10 0x52200af; adjust if b10 ends on its dry fallback):
  - **B11a** `wuji-f=0x25e201ae` (0x1 off, 0x100 on, + APPSYNC + THERMAL + GUARD): 992/1000 bytes.
  - **B11b** `wuji-f=0x35e200af` (0x1 on, 0x100 off, + APPSYNC + THERMAL + GUARD + MIC): 992/1000 bytes.
  - `wuji-autoreset=900` instead of 600 for both (same length; memory: diag-export needs > 600, interactive steps need time).

Rejected: `wuji-battery=N` as the guard switch (value 3 already means "start the SOCCP" in WujiSoccp.cpp:507 and WujiAudio.cpp waitSoccp
reads `>= 2`; a new value would need masking in three readers). `pandora_cpu=3` for thermal (0011 compares `mode >= 2`).

---

## 2. Feature 1: USB to Mac pairing + AppSync sideloading

### 2.1 Official reference (what sheng/aston ship)
- **USB**: sheng QcomDwc3 XDCI + Apple's USB device stack, `usb=1` (UniXNU docs boot-arguments.md:71, gap-account.md:15). lockdownd starts on
  `AppleUSBCableType=USBHost`; Trust completes directly in lock state 3 (`aks-sls=3`, already on wuji's line); lockdownd then starts
  installation_proxy, afc, atc, diagnostics_relay. wuji's port (WujiUsbXdci.cpp + WujiQcomDwc3.cpp, wuji-f 0x100) is device-verified on
  apfs-104: Mac sees `iPad 05ac:12ab` at 480 Mb/s, `idevicepair pair/validate` and idevicesyslog work (judge-usb-input-gpu.md U1-U4: ours is
  required on wuji: SMMU geometry 0xd1000 > official 0xd0000 bound; firmware already maps stream 0x40).
- **AppSync** (sheng reports/ipados27-appsync.md, UniXNU scripts/appsync/README.md; aston carries the same two patches):
  - It is **not** an installd binary patch and not stock AppSync Unified. It is UniXNU's port of AppSync Unified 235aca6 (GPLv3):
    `UniXNUAppSync.dylib` hooks `MICodeSigningVerifier performValidationWithError:` (installd + MobileInstallationHelperService) and
    `FBSSignatureValidationService trustStateForApplication:` (SpringBoard), user `.app` trees under /var only, with method-ABI checks.
  - **ldid signing on device**: `/usr/lib/libunixnu-ldid.dylib` (Procursus ldid + OpenSSL + libplist pinned in signer-sources.json, built by
    signer.py) is loaded *inside installd* (its sandbox forbids fork) and re-signs a rejected bundle ad hoc, keeping entitlements.
  - **Owner-signed copies** of four OS executables, pinned by SHA-256 in scripts/appsync/build.py:24-30 (installd, backboardd, the
    MobileInstallationHelperService, SpringBoard), each with the dylib added; the kernel union-mounts them (`sheng-appsync-runtime.patch`)
    from `/private/var/ngpu/appsync/{lib,libexec,helper,coreservices}` over `/usr/lib`, `/usr/libexec`, the helper's .xpc, and
    `/System/Library/CoreServices`.
  - **Kernel trust** (`sheng-appsync-user-trust.patch`): `ubc_cs_blob_add` registers validated user CodeDirectory hashes in the
    engineering trust cache (dedup, max 65536/boot); exec clears the platform bit for user `.app` main executables.
  - The backboardd copy exists for `BacklightMode.m` (CoreBrightness picks VMBLControl on a "virtual" device; it forces mode 1). wuji
    already solves the same problem in the kernel with 0059 (`wuji-vmm-hide=1`, backboardd sees vmm-present 0). Both select the physical
    control: redundant, not conflicting. Keep 0059 (it also works without AppSync).
  - Install from a Mac with any MobileInstallation client; on device `/usr/libexec/unixnu-appinst`. FairPlay-encrypted apps do not run.
- **Pins checked against wuji's image (new evidence)**: sha256 of the four executables in scratchpad/mnt-ncm (24A446) equals build.py's pins
  exactly (installd 5c80de34..., backboardd fbba7fd2..., helper 154bb529..., SpringBoard 85dfb1b3...). So `appsync/build.py` runs unchanged.
- Verdict (official-first): take the official AppSync runtime verbatim; only the gate changes (no room for `appsync=1`), as 0071 did for
  Bluetooth. Keep wuji's USB fork (evidence above).

### 2.2 Files
| file | change |
|---|---|
| patches/xnu-12377/0074-sheng-appsync-runtime.patch | sheng 639d6a0 sheng-appsync-runtime.patch verbatim except the gate: `wuji-f & 0x20000000` instead of `appsync == 1`; context regenerated after 0071 (sheng's hunk sits right after the bluetooth-runtime printf, which wuji's 0071 also prints). |
| patches/xnu-12377/0075-sheng-appsync-user-trust.patch | sheng's sheng-appsync-user-trust.patch; its 4 `PE_parse_boot_argn("appsync", ...)` sites (appsync_trust.inc twice, kern_exec.c grade:, ubc_subr.c) read wuji-f bit 0x20000000. Check overlap: wuji patches touching kern_exec.c are 0010/0045/0048/0050/0052/0058/0062/0068/0070/0071; none touches ubc_subr.c or kern_trustcache.c. Verify with `git apply` on a fresh clone of feeds/xnu-3199e8bc at ac9718f + the last xnu-patches.list (b10 method). |
| patches/xnu-12377/series | + 0074, 0075 (after 0073) |
| scripts/stage-appsync-runtime.py (new) | the build-boot-runtime.py appsync path (lines 465-481 + trust append 560-583) run by hand on wuji's hand-built addon, exactly as stage-bluetooth-runtime.py does: `appsync/build.py --os-root <mounted OS> --output WORK/appsync` (rejects anything but 24A446), `addon-add-dir.py` with the report's four directories, `addon_hashes(..., appsync_report['system_executables'])` + `trust-append-module.py` for missing CDHashes; same pre-write checks (NGPUADD2 header, 64 MiB cap, trust modules parse). Run after stage-bluetooth-runtime.py and stage-launchd-environment.py. Apple binaries stay out of git. |
| package/WujiUsbXdci.h | `#define WUJI_F_APPSYNC 0x20000000u` (documentation home for the bit; the kernel patches use the literal, as 0071 does) |
| board.toml | wuji-f value; comment block; `[payload.runtime] appsync = true` documented (table stays `enabled = false`, as for audio/BT) |
| porting.toml | new `usb` area (gap-roadmap C8: 50e31bf/apfs-104 evidence, 0x1/0x100 exclusion) and an `appsync` finding; bit list on line 47 |
| tools/WujiCheck (new, own code) | the test app, §6 |

Host prerequisites: `brew install ideviceinstaller` (libimobiledevice's client for installation_proxy; idevicepair/idevicesyslog/ideviceinfo
are already in /opt/homebrew/bin). signer.py downloads ldid/OpenSSL/libplist sources once (pinned archives). The iOS 27.2 SDK is installed
(`xcodebuild -showsdks`), so the test app can be built locally.

### 2.3 Risk
- **Medium.** USB alone is proven; the AppSync layer replaces SpringBoard, installd and backboardd with owner-signed copies through union
  mounts. A failed mount keeps the originals (sheng mounts libexec/helper/coreservices only when the lib mount reports 5/0), but a copy that
  mounts and then fails trust would stop SpringBoard: watch for a SpringBoard crash loop (the 0018 `wuji-crash:` lines).
- The three /usr/libexec stacks: wifi-bin (0062) and appsync libexec both union over /usr/libexec. sheng runs both together (DV), order
  is the same (wifi first, then appsync).
- Size: current addon13 gpuaddon.bin is 34.5 MB of the 64 MiB cap. AppSync adds SpringBoard.app (3.9 MB bundle), installd 0.93 MB,
  backboardd 0.80 MB, helper 0.25 MB and the two dylibs (ldid + static OpenSSL, a few MB): expect ~40-45 MB. Check the cap in the stage
  script and the boot.img size after packaging.
- Loss of the live USB console (0x1 and 0x100 exclude each other, WujiUsbXdci.cpp:55): evidence comes from BootLog on UFS (log=1,
  data-persist=2; read back from Android as log.bin/decode.txt, the existing cycle flow) plus `idevicesyslog` on the Mac (IOLog goes to the
  unified log, WujiLog.h uses IOLogv). The cycle script must not wait for the CDC port in this boot.
- The platform seed changed since apfs-104 (4418efa "own seed"), so the UDID differs: expect a fresh pairing, not the old record.
- Data persistence: `/private/var/ngpu/appsync` stays on Data after this boot. Later images without the bit simply do not mount it; apps
  installed through AppSync then fail to launch (no trust) until the bit is back. Not harmful.
- Rules: GPLv3 attribution of AppSync Unified stays with the runtime (UniXNU ships LICENSE). No App Store/FairPlay: only own unencrypted IPAs.

### 2.4 Log lines
Kernel (BootLog / idevicesyslog):
1. `wuji xdci: start (wuji-f 0x...)` ... `identity on` (apfs-104 sequence, ~36-42 s).
2. `[appsync-runtime] library=5/0`, then `[appsync-runtime] installd=5/0 helper=5/0 SpringBoard=5/0` (5/0 = mounted, marker visible).
3. At the install: `[appsync-trust] loaded user code /private/var/containers/Bundle/Application/<UUID>/WujiCheck.app/WujiCheck`; never
   `[appsync-trust] registration failed`.
Unified log (idevicesyslog):
4. installd: `[UniXNU AppSync] installation adapter active (all user bundles)`; SpringBoard: `[UniXNU AppSync] FrontBoard adapter active
   (all user bundles)`; backboardd: `[UniXNU backlight] physical brightness control selected`. Any `ABI mismatch; inactive` = fail.
5. installd at install: `[UniXNU AppSync] repaired signature: ...WujiCheck.app` (unsigned input takes the repair path).

### 2.5 Pass criteria
- Mac: `ideviceinfo -s` answers (unpaired); Trust prompt appears on the tablet; tap Trust; `idevicepair validate` = SUCCESS.
- `ideviceinfo -k ProductVersion` = 27.0.1, `-k BuildVersion` = 24A446; `idevicesyslog` streams.
- Read-only lockdown checks as gap-roadmap batch B (scratchpad muxq.py): UniqueChipID = the seed (print pass/fail only), ChipID 0x8142,
  ActivationState Activated, SerialNumber empty.
- `ideviceinstaller -i WujiCheck.ipa` ends with "Install: Complete"; the icon appears on the Home Screen; the app launches and stays up
  > 60 s; `ideviceinstaller -l` lists it.
- B11b: after a reboot (and with 0x1 instead of 0x100) the app is still there and launches (AppSync's DV claim "remains installed across
  reboots").
- No regression: SpringBoard reaches the Home Screen as fast as b10, brightness slider still works (0059 + BacklightMode.m).

---

## 3. Feature 2: thermal pressure to iPadOS

### 3.1 Official reference and new evidence from the 24A446 binaries
- Official: sheng `package/ThermalLevel.{cpp,h}` (+ tests/thermallevel_host.c, scripts/check-thermal-level-host.py): publishes
  `AppleSMCSensorDispatcher` + `AppleSMCSensorDispatcherUserClient` (Apple's class names; the AppleSMC kext is not in the image), one key
  `mTPL`, selectors 0 count / 1 codes (60 B) / 2 values (60 B) / 3 write (88 B, dropped), entitlement
  `com.apple.private.smcsensor.user-access`. Written for macOS 27.3 (`thermal-level=1`, needs sheng's ThermalProbe `thermal=1`); multi-source
  fusion with battery temperature (native_battery_stats[4]) and charger thermal level (native_charger_stats[10]). Host-tested; the macOS
  IOPMrootDomain parts are `#if OSX`.
- data-a-live (pandora, iOS 17, iPhone X profile) took the other route: 30+ HID temperature services (PrimaryUsagePage 0xff00 usage 5)
  for thermalmonitord's CLTM (PandoraThermalHID.cpp). It worked but CLTM then drove BackLightCC and set the panel to minimum brightness at
  ~24 s (PLAN.md:609), and the per-product hotspot tables describe Apple's chassis, not this tablet. Not chosen.
- **iPadOS 27 thermalmonitord** (scratchpad/mnt-ncm/usr/libexec/thermalmonitord; disassembly in scratchpad/b11-thermalmonitord.dis and
  b11-tm-ipsw.dis):
  - Product table `/System/Library/ThermalMonitor/J820AP-Info.plist` has `generalProductConfig.usesSMCSensorExchange = true` (and
    needsCLPCClient, usesFolioHelper ...). wuji's hw.model is J820AP (profile `compatible = "J820AP"`; the string is in apfs-132's console).
  - `-[SensorDispatcherHelper init]` (0x100048b60): `IOServiceMatching("AppleSMCSensorDispatcher")`, `IOServiceOpen(type 0)`, sizes 60 B:
    the same protocol as macOS. If the product does not use the exchange it logs `AppleSMCSensorDispatcher not enabled on this device`.
  - 1 s loop (0x100009668): `getValueFromSMCForKey:@"mTPL"`; if the value differs from the last one, -1 and -12700, it calls
    `-[NotificationManager setThermalPressureLevelNotification:]` and logs `<Notice> mTPL = %d`. Then `mTLL` the same way into
    `updateThermalNotification:` (the legacy OSThermalNotificationLevel: torch/backlight/AppTerminate/DeviceRestart mitigations).
  - `setThermalPressureLevelNotification:` (0x100016d38) does `notify_set_state(token, value)` + `notify_post(kOSThermalNotificationPressureLevelName)`
    with **no mapping**, gated by a flag set from an SCPreferences value != kCFBooleanFalse (0x10002be38; most likely `OSThermalNotificationEnabled` in OSThermalStatus.plist, so on by default).
  - Entitlements of thermalmonitord: `com.apple.private.smcsensor.user-access` and the iokit-user-client-class exception
    `AppleSMCSensorDispatcherUserClient`: the sheng user client's initWithTask check passes unchanged.
  - **Units differ from macOS**: the SDK header OSThermalNotification.h defines, for non-macOS, Nominal 0, Light 10, Moderate 20, Heavy 30,
    Trapping 40, Sleeping 50 (macOS: 0..4). sheng's values (1..4) would read as nominal on iPadOS.
  - AppleSMC is not in the 24A446 prelink roots (UniXNU profile ipados-27.0.1-24A446 roots): the two class names are free.
- Verdict: official service verbatim (it is exactly what iPadOS's own daemon consumes on J820), with two wuji adaptations backed by
  evidence: iOS units, and wuji's temperature source and trips. Publish **only mTPL**, not mTLL: mTLL drives backlight caps, app
  termination and device restart, which need Apple's chassis model; leaving the key out makes the daemon skip it (-1).

### 3.2 Inputs and mapping (wuji_cpu thermal state)
- Source: `pandora_cpu_tsens(g, first, count, mean)` exported by 0011 (wuji_cpu.c ~601): g0 = cores 0-5 (tsens1 sensors 0-11), g1 = cores
  6-7 (tsens3 0-3), g2 = GPU (tsens5 gpuss 0-10). Battery: native_battery_stats[4] (0.01 C, WujiBattery keeps sheng's layout; apfs-132
  `temp=2570`), flags [5]; charger: native_charger_stats[10].
- Trips = what wuji_cpu already does (perf-b1-impl P5) and the DT (wuji.dts cpu-0-0-0: thermal-hal 105 C hyst 5, emerg0 112 C hyst 4,
  emerg0-1 114 C hyst 6, reset 125 C; gpuss: tj 105 C):

| sheng level | iOS value | CPU core (hyst) | GPU (hyst) | battery (sheng, hyst 1.5) | meaning on wuji |
|---|---|---|---|---|---|
| nominal | 0 | < 95 | < 95 | < 42 C | no kernel cap |
| moderate | 20 | >= 95 (5) | >= 95 (5) | >= 42 C | wuji_cpu step-down (P5) and GPU cap engage |
| heavy | 30 | >= 105 (5) | >= 105 (5) | >= 45 C | DT thermal-hal trip; firmware LMh clips ("taken") |
| trapping | 40 | >= 112 (4) | - | >= 48 C | wuji_cpu pause (cap 0); 114 C hot-unplug |
| sleeping | (capped to 40) | sheng's 3 s sustained critical | | >= 52 C | wuji has no sleep; never send 50 |

  iOS value = sheng level ? 10 × (level + 1) : 0, clamped to 40. Light (10) is unused, as sheng's macOS mapping has no equivalent.
  Charger thermal level: sheng's 8/12/15 thresholds unchanged.
- Expected on today's boots: the 40-100 s storm reached 105 C before P5; with P5 it should sit around 95-100 C, so moderate (20), maybe a
  short heavy (30), then nominal after ~100 s. That is the natural in-boot test, no forced heat needed.
- What iPadOS does with it: posts `com.apple.system.thermalpressurelevel` → Foundation `ProcessInfo.thermalState` for apps, dasd/DAS
  defers background activities under pressure, media/camera frameworks scale down. CPU frequency stays wuji_cpu's job (no CLPC here), so
  "iPadOS throttles itself" means userspace sheds load; the kernel caps stay as they are.

### 3.3 Files
| file | change |
|---|---|
| package/WujiThermalLevel.cpp (new) | sheng ThermalLevel.cpp: the two classes, the user client, currentLevel/locking, the probe, the row. Changes: no ThermalProbe; an adapter fills `groups[]` from pandora_cpu_tsens (weak import; a negative/absent reading → THERMAL_NONE) and counts samples so the stale logic works; values scaled to iOS units in thermal_level_fill_values; macOS IOPMrootDomain parts stay compiled out; gate `wuji-f & WUJI_F_THERMAL_LEVEL` instead of `thermal-level=1`; IOLog via WUJI_LOG (formats in __DATA_CONST). |
| package/WujiThermalLevel.h (new) | sheng ThermalLevel.h with wuji's trip tables (above), THERMAL_GROUP ids for d0/d1/gpu, and `thermal_level_ios_value()`; tables in __DATA_CONST as sheng already does (SHENG_THERMAL_RO_CONST). |
| package/LegacyDisplayProbe.cpp | `wuji_thermal_level_publish()` in the early list next to wuji_audio_publish / wuji_bt_early (before launchd: SensorDispatcherHelper looks once at daemon start). |
| scripts/check-wuji-thermal-level-host.py + package/tests/wuji_thermallevel_host.c | sheng's host test adapted to the wuji tables and iOS units (ASan/UBSan), official practice. |
| package/WujiCpu.h or WujiDpu.h | `#define WUJI_F_THERMAL_LEVEL 0x00800000u` |
| build recipe / fileset list | add the new .cpp like other package drivers (build-wuji-fileset-ref.py) |
| porting.toml | `thermal` finding (iOS units, J820 exchange, mTPL only) |

### 3.4 Risk
- **Low.** Read-only consumer; a fault in our user client affects thermalmonitord only. Watch: __TEXT budget (metaclass names and vtables;
  b10's check "no __TEXT string/const growth" plus the prelink report), and that pandora_cpu_tsens is callable from the thermalmonitord
  thread context (MMIO reads under no lock in wuji_cpu; same as its 100 ms thread).
- Behavior risk: apps/daemons reacting to 20/30 during the boot storm (that is the intent). If UI work visibly backs off too much,
  clear the bit (A/B).
- If thermalmonitord starts before the service is published, it logs `Could not open connection with AppleSMCSensorDispatcher` and never
  retries: hence the early publish.

### 3.5 Log lines and pass criteria
- Kernel: `wuji thermal: level service published (cpu d0/d1 + gpu + battery), mTPL only, iOS units` (state 1);
  on each change `wuji thermal: level 20 (moderate) cpu 96.4/88.0 gpu 71.2 batt 31.5 C; reads N opens 1 refused 0`;
  a BootLog row every 60 s with sheng's thermal_level_row fields (reads, opens, refused, unsupported, writes).
- Unified log, process thermalmonitord: no `AppleSMCSensorDispatcher not enabled on this device`, no `Could not open connection with
  AppleSMCSensorDispatcher`, no `Failed to query data from SensorDispatcher`; then `<Notice> mTPL = 20` (and maybe `= 30`) during the
  40-100 s storm and `<Notice> mTPL = 0` after it cools.
- Pass: opens >= 1, refused 0, reads ~1/s; the level follows the hottest core with hysteresis (no flapping more than once per 5 s);
  WujiCheck (§6) shows `thermalState` and the raw `com.apple.system.thermalpressurelevel` state change with it; brightness is unchanged
  (no BackLightCC lines), no app termination.

---

## 4. Feature 3: low-battery safe shutdown

### 4.1 Official reference and what is missing
- sheng ShengBattmgr.c:264: `critical = present && external_known && !external && percent <= 2`, published as `setAtCriticalLevel`
  (ShengBattery.cpp:217; wuji's WujiBattery.cpp:215 kept it). Nothing shuts the system down. sheng porting.toml:949 limit: "A low-battery
  shutdown panics in vnode_rele_ext during unmount" (macOS, the userspace shutdown path).
- iPadOS powerd (24A446) posts `com.apple.system.powersources.lowbattery` / `criticallevel` and SpringBoard has `SBLowPowerAlertItem`
  (thresholds by battery level): the **notification part comes from iOS itself** once the IOPMPowerSource reports the percentage.
  Nothing in iOS halts at 0 %: real devices rely on the PMU/gauge cut-off.
- xnu: `kIOPMPowerEmergency` on arm64 without secure hibernation → `privateSleepSystem(kIOPMSleepReasonLowPower)` (IOPMrootDomain.cpp ~8865):
  a **sleep**, which wuji does not support (platform sleep is batch C2). Do not use it.
- **wuji has no halt handler on iPadOS**: BootReset.c installs the sheng PSCI SYSTEM_OFF/SYSTEM_RESET handler (BootPower.h,
  0x84000008/0x84000009) only under `#if XNU_TARGET_OS_OSX` (BootReset.c:12-58, SourceStorage.cpp:293-295). So `reboot_kernel(RB_HALT)`
  and Settings > Shut Down currently end in PEHaltRestart(kPEHaltCPU) with whatever (if anything) owns PE_halt_restart on iPadOS.
  wuji's autoreset uses PSCI SYSTEM_RESET2 directly (apfs-132: "PSCI version 0x10001", reset at 600 s).
- Gauge: WujiBattery (SOCCP battmgr, qti ids) gives percent, uV, uA (discharge positive), temp, status, USB online every 30 s
  (apfs-132: 4.42-4.50 V at 100 %, design 7470 mAh, 17 cycles). The DT has only BCL brown-out levels (vbat 2.8/2.6/2.3 V), too late for
  a clean halt; the gauge's own empty point lives in the SOCCP firmware.

### 4.2 Design
1. **iPadOS halt handler (official code, guard bit)**: compile BootReset.c's platform handler for iPadOS too, but install a variant that
   handles **only** kPEHaltCPU / kPEUPSDelayHaltCPU → PSCI SYSTEM_OFF when `PSCI_FEATURES(SYSTEM_OFF) >= 0`; every restart type returns -1
   (restart behavior unchanged; autoreset keeps its own SYSTEM_RESET2). Same compare-exchange: if something already owns PE_halt_restart,
   log "retained" and rely on step 4's direct call. Install from SourceStorage.cpp next to the macOS call, under WUJI_F_POWER_GUARD.
   Side effect wanted: Settings > General > Shut Down powers the tablet off instead of hanging.
2. **Guard state machine** in WujiBattery's work loop (no new thread), on every refresh:
   - inputs: percent, mV, mA (discharge > 0), external (USB online), status; uptime.
   - refresh period 30 s; 10 s while percent <= 10 or mV < 3600 with no external power.
   - `low` (log only): percent <= 5 while discharging.
   - `critical`: no external power, discharging, uptime >= 120 s, and either percent <= 3 on 2 consecutive refreshes or mV <= 3450 on 3
     consecutive refreshes. Then setAtCriticalLevel(true) + updateStatus (powerd → criticallevel; deviation from sheng's <= 2 so the flag
     precedes our halt), and a 60 s grace.
   - `urgent`: mV <= 3300 twice, or percent == 0: grace 10 s.
   - external power returns during grace → cancel, clear the flag.
   - end of grace: with WUJI_F_POWER_GUARD, quiesce audio (0069 already runs on shutdown), then `reboot_kernel(RB_HALT, "low battery")` on
     a kernel thread (BootLog.c clean_reboot pattern: SIGTERM to every process so logd flushes, sync, unmount, PEHaltRestart). If the tablet
     is still running 40 s later: sync once more and call PSCI SYSTEM_OFF directly (BootLog's 40 s direct-reset pattern). Without the
     bit: log "would halt now (dry)".
   - Thresholds 3 % / 3450 mV / 3300 mV are judgments for a 4.48 V HV single cell with 10 s filtering; record them in porting.toml as
     tunables, revisit with B11c data.
3. Panic fallback: if the orderly path hits sheng's unmount panic, the panic restart goes to fastboot/Android, which shuts down on its own
   at its empty point. Data image safety then equals today's long-press behavior.

### 4.3 Files
| file | change |
|---|---|
| package/BootReset.c | iPadOS halt-only variant of boot_reset_install_platform (BootPower.h unchanged, it already dispatches by type) |
| package/SourceStorage.cpp | call it on iPadOS when wuji-f & 0x400000 |
| package/WujiBattery.cpp | guard state machine, faster refresh when low, critical flag from the guard, halt thread + 40 s fallback, guard row |
| package/WujiBattery.h or WujiUsb.h | `#define WUJI_F_POWER_GUARD 0x00400000u` |
| porting.toml | power area: thresholds, the halt path, the sheng limit |

### 4.4 Risk
- Plugged in (every fastboot boot starts plugged): the guard cannot fire (`external` and percent ~100). Bugs show as wrong rows only.
- **Halt handler**: low risk; it only changes what happens on a halt, which today does not power off.
- Armed real trigger (B11c): **medium**: first iPadOS run of reboot_kernel(RB_HALT) under data-persist=2 (writes to
  /data/unixnu/wuji-data.img through RamBlock); sheng's macOS unmount panic. Settings > Shut Down in B11a is the rehearsal.
- False trigger from a bad gauge read: needs 2-3 consecutive readings, discharging and no USB, after 120 s.

### 4.5 Log lines and pass criteria
- Boot: `[power] platform handler installed off=1 (halt only)` (or `retained` + who owns it); `wuji battery guard: armed (critical <= 3 %
  or <= 3450 mV x3, grace 60 s)`.
- Every 5 min and on any state change: `wuji battery guard: 100% 4416 mV -53 mA ext 1 -> idle`.
- Critical: `wuji battery guard: critical (3%, 3431 mV, 412 mA out), halting in 60 s unless power returns`; cancel:
  `wuji battery guard: power returned, halt cancelled`; halt: `wuji battery guard: halting now` → launchd shutdown lines →
  `[power] platform request 0 off=1 reset=1` → `[power] PSCI 84000008 returned ...` only if it failed.
- B11a pass: guard row present and idle; Settings > General > Shut Down (last step of the boot) powers the tablet off (screen dark, no
  reboot; with the cable in, the tablet may come up in Android's off-mode charging, which is fine); the next RAM boot reaches the Home
  Screen with WujiCheck still installed (Data intact).
- B11c pass (optional drain test): iOS shows its low-battery alerts (20/10 %, SBLowPowerAlertItem), then at 3 % the critical row and,
  60 s later, power-off; BootLog read from Android afterwards contains the halt lines; next boot's Data is intact.

---

## 5. Feature 4: microphone input path (feasibility)

### 5.1 Official reference
- sheng: DV on iPadOS 27 ("play music and record in Voice Memos", `adsp=2 audio=14`, porting.toml audio evidence). HAL
  `hal/ShengAudioPlugIn.c` already has a **mono input stream** ("Microphone", kAudioStreamTerminalTypeMicrophone, object 4) fed from a
  capture ring shared with the kernel service; StartInput/StopInput selectors exist.
- sheng kernel (AudioProbe.cpp 630-700, 767-900; ShengAudioReach.c 144-240): rails, PRM clocks (AR_CLK_TX_CORE_MCLK 0x30c,
  AR_CLK_VA_CORE_MCLK 0x307), graphs AR_SG_MIC 0x4007 (codec DMA source, LPAIF_RXTX, **CODEC_TX3**) + AR_SG_CAPTURE 0x4003 (convert →
  encoder → shared-memory read), READ_DONE buffers into the ring; a 2 s capture test gates input requests.
- sheng's mics are analog (AMIC3 via WCD938x on the TX SoundWire master, codec reset pin, SoundWire register traffic).

### 5.2 wuji hardware (new evidence)
- Android config (scratchpad/lnv/cfg/resourcemanager_canoe_qrd.xml:174, 309): handset-mic and speaker-mic use
  `CODEC_DMA-LPAIF_RXTX-TX-3`, 2 ch, 48 kHz: **the same back end as sheng**.
- mixer_paths_canoe_qrd.xml: `TX DMIC MUX0 = DMIC0`, `TX DMIC MUX1 = DMIC1`, `TX_AIF1_CAP Mixer DEC0/DEC1`, `TX_DEC0/1 Volume 84`,
  `TX_CDC_DMA_TX_3 Channels Two`: **two digital mics straight into the TX macro**, no WCD codec, no SoundWire (the DT's WCD939x/9378/937x TX
  slaves are all `status = "disabled"`; `wcd939x_i2c@e` is the USB-C audio switch).
- DT: lpass-cdc version 7; `tx-macro@6AE0000` (same address as sheng's kTxMacro), `qcom,tx-dmic-clk-div-factor = 4`; va-macro @7660000
  (sheng 0x6d44000); LPI TLMM `lpi_pinctrl@07760000` (sheng 0x6e80000), DMIC0 clk gpio6 func1 (data gpio7 func1, wuji.dts:27783), cdc_dmic01_pinctrl;
  supplies `dmic-avdd` = pmh0101 L10B (1.8 V), `dmic-dvdd` = pmh0101 L11B (1.2 V), both RPMh VRM (`wuji_rpmh_vrm_on` exists in
  Sm8850Rpmh.h).
- wuji service today: WujiAudio.cpp:1458-1459 accepts ShengAudioStartInput/StopInput but "nothing captures (no microphone path: the
  plug-in's input reads silence)" (WujiAudio.cpp:1178-1179); `inRing` is already mapped for the plug-in. WujiAudioReach has playback graphs
  only.

### 5.3 Feasibility verdict
**Feasible, kernel-only, simpler than sheng** (no codec, no SoundWire): rails + LPI pins + TX macro DMIC/decimator + two graphs +
capture pump. No userspace change (sheng's plug-in already exposes the input). Start mono (DMIC0 → DEC0, channel mask 0x1), as the plug-in
is mono; stereo later. Risk medium-high because every new LPASS write is a first on SM8850.

### 5.4 Files
| file | change |
|---|---|
| package/WujiAudioMic.c (new) | (a) rails: wuji_rpmh_vrm_on L10B 1.8 V, L11B 1.2 V through the shared apps-RSC owner (3 ACTIVE TCS for 5 users: same owner path as WCN/touch, sheng "TCS 2 under AppsSmmuLock" note); (b) LPI TLMM DMIC0 clk/data to func1 per DT active state (register stride from Linux pinctrl-lpass-lpi for this LPASS generation; verify in the survey); (c) TX macro: DMIC0 clock divider from the DT factor, DEC0 input mux = DMIC0, decimator enable/HPF/volume 84, per Linux sound/soc/codecs/lpass-tx-macro.c and the mixer path; (d) a read-only survey of TX macro, LPI TLMM and VA macro id/control registers **after** the PRM votes. |
| package/WujiAudioReach.c/.h | port sheng ar_open_mic_device / ar_config_mic_device (LPAIF_RXTX, CODEC_TX3, mask) / ar_open_capture_stream / ar_config_capture_stream / the read command (verbatim structure, wuji_ prefix as the playback ones) |
| package/WujiAudio.cpp | capture side of the pump: on WUJI_F_MIC after SPF ready, PRM clock votes (TX/VA core MCLK), a 2 s self-test (graphs PREPARE/START, READ_DONE periods into the second half of the DSP buffer, stats), then serve input requests (start/stop graphs on want & ShengAudioInputRunning, fill inRing, ShengAudioInputRunning state bit), as sheng AudioProbe.cpp 630-700; stop in reverse order, quiesce on shutdown (0069) |
| package/WujiAudio.h | `#define WUJI_F_MIC 0x10000000u`; native_mic_stats / native_mic_capture rows (sheng names) |
| porting.toml | audio area: capture path, proprietary inputs (none new: hand graph, no ACDB) |

### 5.5 Risk
- **Medium-high**: unclocked LPASS register access can hang the bus (whole kernel): survey only after the PRM votes and only the blocks
  the TX/VA clocks cover; TCS contention on the apps RSC; SPF may refuse the codec-DMA-TX graph on SM8850 (module/IID differences); the
  lpass-cdc v7 TX macro map may differ from what Linux upstream covers.
- Code size: ~200-300 lines C; keep all formats/tables in __DATA_CONST (WujiLog.h, WA_STR) and re-check the __TEXT report.
- Privacy UI: the first Voice Memos / WujiCheck recording asks for microphone permission (TCC); the user taps Allow.
- Not combined with an AppSync/USB first boot: audio is the subsystem with the most recent regressions (apfs-125 audiomxd, apfs-131 IO
  thread); attribution needs the live console.

### 5.6 Log lines and pass criteria
- `audio: mic rails L10B 1800 mV L11B 1200 mV on (tcs N)`; `audio: mic survey tx-macro ... lpi dmic0 cfg ... va ...` (values only);
  `audio: mic pins dmic0 clk/data func1`; `audio: mic graphs 0x4007/0x4003 accepted`;
  `audio: mic test 2 s: frames 96000 periods P peak X rms Y nonzero Z%`; on input requests `audio: capture start (request)` /
  `audio: capture stopped (frames F, late L, dropped D)`; stats rows [mic] / [mic-cap] every 30 s while running.
- Pass: test frames > 0, peak/rms clearly above the quiet-room floor when the user claps near the tablet (sheng's quiet room: peak 128);
  Voice Memos records 10 s of speech and plays it back through the speakers (needs b10's 0x1000000) intelligibly; audiomxd IO keeps
  `late 0` (or near), no `IO Stopped`; WujiCheck's level meter moves with sound.
- Fail → next boot: clear 0x10000000 (dry), keep the survey numbers for the register map.

---

## 6. Test vehicle: WujiCheck.app (own code, unsigned IPA)

One small SwiftUI app checks three features from userspace and is itself the AppSync test case:
- `ProcessInfo.processInfo.thermalState` + `NSProcessInfoThermalStateDidChange` observer, plus the raw value from
  `notify_register_check("com.apple.system.thermalpressurelevel")` / `notify_get_state` (shows 0/20/30 directly).
- `UIDevice.current.isBatteryMonitoringEnabled = true`; batteryLevel/batteryState; `UIDevice.batteryLevelDidChangeNotification`.
- AVAudioSession `.record` + AVAudioRecorder metering (averagePower/peakPower), Info.plist `NSMicrophoneUsageDescription`.
- Each change also goes to `NSLog("[WujiCheck] ...")` for idevicesyslog.
Build: `xcodebuild -sdk iphoneos27.2 -arch arm64 IPHONEOS_DEPLOYMENT_TARGET=27.0 CODE_SIGNING_ALLOWED=NO`, then
`Payload/WujiCheck.app` zipped to WujiCheck.ipa. Unsigned on purpose: it takes AppSync's repair path (Signing.m + ldid in installd), the
case sheng verified. Source would live in wuji-align/tools/WujiCheck (not created now: the tree is frozen while b10 boots).

---

## 7. Which features share a boot

| boot | wuji-f | features | why together / apart | user steps | evidence channel |
|---|---|---|---|---|---|
| **B11a** | 0x25e201ae (+ wuji-autoreset=900) | USB 0x100, AppSync, thermal level, power guard (+ iPadOS halt handler) | all three are low/medium, independent subsystems, and AppSync needs 0x100 for the install; thermal and guard are read-mostly and cheap to attribute through their own rows | 1) cable stays in after fastboot boot; 2) Mac: `ideviceinfo -s`; tap Trust; `idevicepair validate`; start `idevicesyslog > b11a-syslog.txt`; 3) `ideviceinstaller -i WujiCheck.ipa`; open WujiCheck; watch thermal state during 40-100 s if possible (install can be done after; the storm is logged anyway); 4) last: Settings > General > Shut Down | BootLog on UFS (log.bin/decode.txt next Android boot), idevicesyslog file on the Mac; no CDC console |
| **B11b** | 0x35e200af (+ wuji-autoreset=900) | microphone (survey + capture), AppSync persistence, thermal + guard regression | mic needs the live console (new LPASS writes, hang risk); AppSync/thermal/guard are already proven by B11a, so they only add regression coverage; 0x1 back means no USB pairing this boot (not needed) | 1) normal cycle with console; 2) open WujiCheck (installed in B11a): app launches = persistence pass; allow microphone; clap/talk; 3) Voice Memos: record 10 s, play back | CDC console (console-wuji.txt) + BootLog |
| **B11c** (optional) | B11a or B11b value with the guard bit | armed low-battery halt for real | needs the battery at ~6 % and the cable unplugged after boot, so neither console nor USB pairing; long (about 20-30 min at ~2.5 W) | drain under Android to ~6 %; fastboot boot; unplug; leave screen on (auto-home) until it powers off; boot Android and pull BootLog | BootLog only |

Ordering: b10 result first (it decides the base value and whether 0x1000000 stays). Then B11a (it installs the app B11b re-launches).
If B11a's SpringBoard fails: clear 0x20000000 only (keeps USB/thermal/guard data). If pairing fails: the bits for thermal/guard are
still judged from BootLog. If the shutdown test hangs: long-press power as today; the "[power]" lines say which path ran.

Build checks before each boot (b10 practice): cc1 builds -Werror for every changed file, section growth with no __TEXT string/const
growth (prelink report), `git apply` of the full series on a fresh clone, board/porting toml parse, kernel_args length 992, stage scripts'
addon cap/trust checks, host tests (thermal level), and `appsync/build.py` pin check (already confirmed by hand above).

---

## 8. Evidence index (new in this design)
- thermalmonitord 24A446: mTPL loop 0x100009668-0x1000097d4; setThermalPressureLevelNotification: 0x100016d38; SensorDispatcherHelper init
  0x100048b60; OSThermalNotificationEnabled flag write 0x10002be48. Files: scratchpad/b11-thermalmonitord.dis (otool),
  scratchpad/b11-tm-ipsw.dis (ipsw), scratchpad/b11-thermalmonitord.bin (copy of the Apple binary, scratch only, never into git).
- mnt-ncm/System/Library/ThermalMonitor/J820AP-Info.plist: usesSMCSensorExchange true.
- MacOSX SDK libkern/OSThermalNotification.h:45-61: non-macOS pressure values 0/10/20/30/40/50.
- AppSync pins: shasum of the four mnt-ncm executables = UniXNU scripts/appsync/build.py:24-30.
- powerd/SpringBoard strings: com.apple.system.powersources.criticallevel, SBLowPowerAlertItem (shared cache).
- xnu IOPMrootDomain.cpp ~8841-8888 (OverTemp → sleep, PowerEmergency → sleep on arm64 without secure hibernation).
- wuji BootReset.c:12-58 + SourceStorage.cpp:293-295: PSCI halt handler macOS-only.
- wuji.dts: cpu-0-0-0 trips (105/112/114/125), gpuss-0 (105/125), vbat BCL (2.8/2.6/2.3 V), lpass-cdc v7, tx-macro@6AE0000,
  lpi_pinctrl@07760000, dmic supplies L10B/L11B.
- lnv/cfg: resourcemanager handset/speaker mic = CODEC_DMA-LPAIF_RXTX-TX-3; mixer_paths: DMIC0/DMIC1 → DEC0/DEC1.
