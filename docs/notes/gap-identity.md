# gap-identity: serial number and device identity on wuji (TB324ZC, iPadOS 27.0.1 24A446)

Read-only survey, 2026-12-16. No project file edited, nothing flashed, no adb writes. Sources checked: UniXNU 46e7331,
UniXNU-sheng 639d6a0, UniXNU-aston b8832d7, UniXNU-pudding 6571dfc, and wuji-align as it is on disk.
The wuji seed value was not read: it lives in a GitHub secret and in local environments only.

## 中文摘要

- 官方只有一个身份输入：平台种子 `--unique-chip-id` / `UNIXNU_UNIQUE_CHIP_ID`。它写进 ADT 的 `/chosen/unique-chip-id`，
  也就是 Apple 设备上 ECID 的位置。官方要求种子不进任何仓库。sheng 把它定义为“软件身份种子，不是 Apple 芯片 ID”，
  格式是 8 位十六进制；erhai 用的是本机高通芯片序列号。下面这些值全部由这个种子派生：
  IOPlatformUUID、SoftwareAES 0x899/0x8a4 软件密钥、AKS 钥匙包包裹密钥、Wi-Fi/BT 本地管理 MAC、显示 ContainerID。
- 官方不发布 SerialNumber、MLB、region-info，也不发布任何真实 Apple 设备的标识。
  机型类信息（iPad17,3 / J820 / chip-id 0x8142 / board-id 12）是公开的机型常量，不是某台设备的标识。
  激活走开发熔丝 ADT 值的原生路径，不需要激活记录。
  基带序列号用一个固定占位值（"no real serial number leaves this machine"）；IMEI/ICCID 用本机调制解调器和 SIM 的真实值。
- wuji 的机制和官方一致：SoftwareAES、KeyStoreProbe、Wi-Fi/BT MAC 派生都逐字照搬 sheng，工厂 wlan_mac.bin 从不暂存。
  **但是 wuji 的种子很可能是 `0x1`**：HANDOFF 里本地重打包用的是 `UNIXNU_UNIQUE_CHIP_ID=0x1`，CI 和 README 的示例也是
  `0000000000000001`。这样 ECID=1，UDID、MAC、钥匙包密钥会和其他也用示例值的板子完全一样。
  在任何 Apple ID 尝试之前，必须把种子换成由联想硬件派生的值（高通 soc0 serial_number 或其哈希）。
  另外，workflow 注释里写的“TB324ZC ECID”说法不对：联想设备没有 ECID。
- 换种子后，持久 Data（data-persist=2）的钥匙包无法再解开，必须 data-reset=1。CI 和本地必须用同一个种子。
- 超出范围、不应该做的事：伪造或复用真实 Apple 的序列号、ECID、UDID、MLB、IMEI、激活记录、ADI/BAA 材料。
  Find My、激活锁、iCloud 钥匙串、BAA 都需要 Apple 签发的、绑定真实设备身份或 SEP 的凭证，这些不做。

## 1. Why identity matters

| Consumer | Reads | Effect on this port |
| --- | --- | --- |
| XNU IOPlatformUUID / gethostuuid() | /chosen unique-chip-id + chip-id | Without them, a process calling gethostuuid() with zero timeout waits forever (UniXNU docs/zh/porting/device-tree.md:168,180). The MobileGestalt cache is keyed by build and platform UUID (docs/guide/mobilegestalt.md:95). |
| MobileGestalt UniqueChipID / ECID, UDID | /chosen unique-chip-id, chip-id (udid-version) | lockdown/Finder pairing, ideviceinfo, and the device ID that Apple services see. |
| AppleKeyStore software wrapping (keychain, BT pairing keys) | native_aks_device_id = /chosen unique-chip-id | A changed seed makes every keybag wrapped before it unreadable (sheng KeyStoreProbe.cpp:67-80; docs/zh/porting/bluetooth.md:105-106). |
| SoftwareAES 0x899 (FairPlay local state /var/db/adi, fpsd) and 0x8a4 (nonce entangling) | SHA-256(label, unique-chip-id) | Anisette and akd on sheng macOS depend on these (UniXNU drivers/SoftwareAES/NativeAES.cpp:28-63). |
| wifid / MobileGestalt WifiAddressData, Settings Wi-Fi row | /chosen mac-address-wifi0, /arm-io/wlan local-mac-address | wifid aborts a join without it (sheng WifiProbe.cpp:983-994). |
| bluetoothd | /chosen mac-address-bluetooth0, bluetooth IOService local-mac-address | BD address (sheng BluetoothProbe.cpp:239-272). |
| mobileactivationd | /chosen certificate-production-status 0, effective-production-status-ap 0, certificate-security-mode 1, effective-security-mode-sep 1 | Native activation path without an activation record (docs/guide/skip-setup.md:78-85). |
| akd/AuthKit, IDMS, iCloud, Find My, BAA | machine ID, Anisette, SEP keys | sheng macOS: sign-in works; BAA fails (no SEP key, -26275); iCloud Keychain: IDMS 401, machine ID not on the account (sheng porting.toml:1284). |

## 2. What the official project does, item by item

| Identity item | Official source of the value | Real Apple identity? |
| --- | --- | --- |
| ECID / UniqueChipID (`/chosen/unique-chip-id`, u64) | The board's "platform seed": `--unique-chip-id HEX` or `UNIXNU_UNIQUE_CHIP_ID`, required when `[payload.adt] unique_chip_id = "required"`. The payload step refuses to build without it, and the seed is "not stored in any repository" (scripts/unixnu/payload.py:182-185, devicetree.py:311-318; docs/porting/packaging.md:53,70-72: "the images bake it, so they serve that device alone"). sheng: 8 hex digits, "software identity seeds, not Apple silicon IDs" (make-sheng-adt.py:84-85; .github/workflows/package.yml:74-79). erhai's workflow "accepts the 64-bit Qualcomm chip serial of the unit" (device-records/erhai-xingxing19035.toml). fuxi: a fixed bring-up seed in CI is a known limit; "replace it with the phone's own before a payload carries user data" (docs/devices/fuxi-kashewaro.md:629,634). | No. It is the unit's own value (Qualcomm chip serial) or a value the owner picks. |
| chip-id (`/chosen/chip-id`, u32) | `[payload.adt] chip_id`: the ApChipID of the target restore image (0x8142 for iPad17,3 on sheng and aston). Some iOS 16 boards use the Qualcomm soc_id instead (apollo: 0x164). | A model-class constant, not per device. |
| model / target-type / compatible, board-id, security-domain | OS profile (ipados-27.0.1-24A446/profile.toml:49-65): iPad17,3, J820, J820AP, board-id 12, security-domain 1. Board `/product` model J120AP plus `/buttons home-button-type 2` for the swipe gestures (sheng board.toml:123-131). | Public model identifiers, shared by every unit. |
| Activation security tuple | Profile `/chosen` u32 0,0,1,1: a development-fused board; mobileactivationd takes its native path without an activation record. macOS denies mobileactivationd instead (deny-exec, macos-droidvm-k27-parity.patch). | Not an identity. |
| SerialNumber (IOPlatformSerialNumber, ADT serial-number), MLB, region-info, model-number | **Not published by any official tree** (no hit in UniXNU scripts, drivers, profiles or patches, nor in sheng, aston or pudding). The only "serial" values are a GOP EDID SerialNumber 0 and the audio plug-in "0001". | Nothing is faked. |
| IOPlatformUUID | Generated by XNU from unique-chip-id + chip-id. | Derived. |
| Wi-Fi MAC | FNV-1a(unique-chip-id), locally administered unicast (bit 1 set), published at runtime to /chosen mac-address-wifi0 and /arm-io/wlan local-mac-address, and served as the firmware's wlan_mac.bin (sheng WifiProbe.cpp:956-994; ShengEthernet.cpp:133). | No. The factory MAC is not used. |
| Bluetooth BD address | FNV-1a("unixnu-bluetooth" ‖ unique-chip-id), locally administered (sheng BluetoothProbe.cpp:239-272; docs/zh/porting/bluetooth.md:84). | No. |
| Display / touch ContainerID | FNV-1a(unique-chip-id, "builtin-display-container"), UUID v5 bits (GopFramebuffer NativeLegacyDisplay.cpp:2187-2200). | No. |
| AKS device ID, FairPlay and nonce keys | unique-chip-id directly, or SHA-256 with domain labels (KeyStoreProbe.cpp; NativeAES.cpp). | No. |
| `random-seed` | os.urandom(256) at each payload build (devicetree.py:309). | Entropy, not identity. |
| IMEI, ICCID, IMSI | The unit's own modem and SIM: "with the device's factory FSG data, About shows IMEI" (drivers/QcomBaseband/README.md:16); ICCID and IMSI are read from the card. | Lenovo or Qualcomm values of this unit. Legitimate. |
| Baseband chip ID and serial (BHI, Sahara, BSP 0xb001) | Chip ID is the Mav16 baseband class constant from Apple's Info.plist. Serial is a fixed placeholder, `CBS_SERIAL 0x0c0ac42b`, commented "no real serial number leaves this machine" (QcomBaseband baseband/coachz_bb_sahara.h:39-40). BSP returns the same values (coachz_bb_data.h:339-348). CommCenter's postponement-ticket gate is removed by a hash-checked patched copy (platform/coachz/README.md:31). | A placeholder. Activation is not attempted. |
| MobileGestalt cache | Delete the cache or rebuild Data after any identity change (docs/guide/mobilegestalt.md:93-96). | n/a |
| Apple ID (akd/Anisette) | **macOS only** (sheng): SoftwareAES 0x899, FairPlayIOKit prelinked in the macOS profile roots (profile.toml:55-60), and the official `macos-vmm-present-proc-filter.patch` with `vmm-hide=adid,fairplayd,fairplaydeviceidentityd,akd`. Sign-in completed; BAA and iCloud Keychain failed. On iPadOS 27: "fairplayd.A2 and adid stay disabled: with both enabled, SpringBoard does not finish starting" (sheng porting.toml). No iPadOS board has signed in. | The user signs in on the device; the port supplies only software keys derived from its own seed. |

Compliance verdict: the official approach stays within the rules. The ECID slot holds the unit's own non-Apple value or an
owner-chosen seed. MACs are locally administered and derived. Serial and MLB are never published. The baseband serial is a
placeholder. IMEI and ICCID are the unit's real modem and SIM values. Nothing copies a real Apple device.

## 3. What wuji publishes today

| Item | wuji state | Same as official? |
| --- | --- | --- |
| Root identity | Profile values iPad17,3 / J820 / J820AP; board.toml `[payload.adt] chip_id = "8142"` (the earlier "33090" bug noted in wish-apple.md is fixed); `/product model = J120AP`; `home-button-type 2`; `unique_chip_id = "required"`. | Yes, the same as sheng. |
| Security tuple | Inherited from the profile (0,0,1,1); board.toml does not override it. | Yes. |
| Platform seed **value** | Not in git (correct). **But**: docs/HANDOFF.md:72 does the local fast repack with `UNIXNU_UNIQUE_CHIP_ID=0x1`. The README (README.md:26), the roadmap and the CI check (.github/workflows/package.yml:8,126) suggest `0000000000000001`. The workflow comment reads "or TB324ZC ECID": wrong, because a Qualcomm or Lenovo unit has no ECID. The CI check allows 8-16 hex digits; sheng requires exactly 8. | **Gap.** If the seed is 0x1, wuji has ECID 1, UDID 00008142-0000000000000001, and the Wi-Fi MAC, BD address, AKS key and FairPlay key of every other board built with the example value. It is not unique per unit, and it may differ between CI and local builds. |
| SerialNumber / MLB / region-info | Absent (wish-apple.md: scan of the built payload.img). | Yes. Nothing is faked. |
| Wi-Fi MAC | package/WujiWifiProbe.cpp:452-500 uses sheng's boardMac verbatim and publishes /chosen mac-address-wifi0 and /arm-io/wlan local-mac-address from the late probe (wuji-f 0x2); it serves wlan_mac.bin from the seed. The factory peach_v2 wlan_mac.bin "is the device identity and is never listed or staged" (porting.toml:385; firmware/peach/README.md:11-12). | Yes. |
| BT address | package/WujiBt.cpp:590-598, WujiBt.h:36 (wuji_bt_address) uses sheng address() verbatim. | Yes. |
| AKS device ID | package/KeyStoreProbe.cpp:68-80 (sheng verbatim). | Yes. |
| SoftwareAES | Component included (board.toml [components], kernel archives); kern.unixnu_fairplay_diag is exported (BootDiagExport.c, FairPlayDiagExport.h). | Yes. |
| vmm-hide for the Apple ID daemons | package/BootWatchdogPolicy.c:71-77 carries the vmm-hide list only under `XNU_TARGET_OS_OSX`. wuji's own patch 0059 (`wuji-vmm-hide=1`) hides vmm-present from backboardd only (CoreBrightness). The official per-process filter patch is only in the macOS profile series. FairPlayIOKit is not in the iPadOS prelink roots. | **Gap** for any iPadOS Apple ID attempt. |
| Apple ID daemons | lite=1 disables com.apple.adid, com.apple.fairplayd.A2, identityservicesd, CommCenter, searchpartyd, findmybeaconingd (BootWatchdogPolicy.c:31-40; fairplayd.A2 looped 22 times in 6 minutes, int-176). | The same stance as sheng iPadOS. |
| MobileGestalt cache | WujiUiProbe.c:79 checks only that the cache is present; MobileGestaltHelper rebuilds the cache it dropped at about 61 s (WujiWifiProbe.cpp:870-873). | OK. |
| IMEI / modem identity | Not reached: no MPSS or QMI yet; CommCenter is disabled by lite=1. | n/a (cellular area). |

## 4. Gap and steps (compliant path only)

1. **Choose a per-unit seed derived from Lenovo/Qualcomm hardware, as erhai does.** Read-only from Android:
   `adb shell cat /sys/devices/soc0/serial_number` (Qualcomm chip serial, decimal; convert it to 8 hex digits as sheng's format
   expects). Keep the value only in the GitHub secret and in a local `unixnu.local.toml` or env file that is in no repository. Do not
   print it in logs or porting.toml. Use the same value in CI, the HANDOFF fast repack and every local build. An optional privacy
   variant is a truncated SHA-256 of the serial and a label. It is not documented upstream, so the plain serial (erhai) is the official
   form.
2. Fix the wording in `.github/workflows/package.yml:8`, `README.md:26`, `docs/PORTING_ROADMAP.md:40` and `docs/HANDOFF.md:72`. Drop
   "TB324ZC ECID", state "the unit's Qualcomm chip serial (8 hex digits)", and consider tightening the check to `^[0-9a-fA-F]{8}$` as
   sheng does. Doc and CI change only; it needs the user's go-ahead to commit.
3. Changing the seed changes the AKS wrapping key, FairPlay keys, MACs and IOPlatformUUID. Plan one boot with `data-reset=1` (fresh
   persistent Data in /data/unixnu/wuji-data.img). The MobileGestalt cache invalidates itself because it is keyed by the platform
   UUID. Old Wi-Fi networks and BT pairings are lost, which is expected.
4. Verify read-only over USB lockdown (scratchpad/muxq.py): read UniqueChipID, ChipID, UniqueDeviceID, ActivationState, SerialNumber
   and HardwareModel. Expect ChipID 0x8142, UniqueChipID equal to the seed, ActivationState Activated, and SerialNumber empty or
   unknown. Record only "set / matches seed", never the value.
5. Leave SerialNumber unpublished, as upstream does. If a later service proves it needs a non-empty serial, use a clearly synthetic
   string that no Apple serial format can match (for example one containing a '-' plus a seed hash), add it as a board option, and
   raise it upstream first. Never use an Apple-format serial taken from any real device.
6. Cellular identity (when that area starts): IMEI comes from the tablet's own modem EFS (fsg/modemst1/modemst2). These are dumped
   read-only to the host and never committed; rmtfs writes stay in RAM only, as QcomBaseband does. Keep QcomBaseband's placeholder
   baseband serial; do not attempt cellular activation with Apple (albert). CommCenter has to come off the lite=1 list for this work.
7. Apple ID on iPadOS (later, after Wi-Fi in Settings works), only through the official macOS mechanism ported to the iPadOS series:
   generalise 0059 to the official `macos-vmm-present-proc-filter.patch` semantics (`vmm-hide=akd,adid,fairplayd,...`), test
   FairPlayIOKit in the iPadOS prelink roots, and re-enable adid and fairplayd.A2 one at a time (sheng: both together stop
   SpringBoard). The user types their own credentials on the device. Watch `kern.unixnu_fairplay_diag` for 0x899 uses.

Out of scope (refuse): forging or reusing a real Apple serial, ECID, UDID, MLB, IMEI from an Apple device, activation records,
ADI/Anisette blobs or BAA certificates from another device; Find My / Activation Lock; iCloud Keychain and BAA (they need SEP-bound
keys Apple will not accept from software); any per-device Apple credential.

## Feasibility

- Seed replacement (steps 1-4): hours, low risk. It costs one Data reset, and it is the prerequisite for anything account-related.
- Apple ID on iPadOS (step 7): uncertain, from days to weeks. No reference has it; the best case is sheng-macOS parity, meaning
  sign-in without iCloud Keychain or BAA.
- iCloud sync, push, App Store FairPlay apps, Find My: not reachable without real Apple device credentials. Out of scope.
