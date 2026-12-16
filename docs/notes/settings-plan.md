# wuji apfs-127: Settings has no Wi-Fi row, Bluetooth is off. Adversarial check and plan

Inputs:
- live USB console: usb-live127.txt
- apfs-126 unified log extracts: ul126-wifi.txt, ul126-mgwifi.txt, bt126.txt
- libMobileGestalt disassembly: mg.s
- worktree: wuji-align, at commit 116f4cb plus the uncommitted batch 8 audio work
- references: refs/UniXNU-sheng (639d6a0), refs/QcaBluetooth, and the official UniXNU docs and device records

## 1. Wi-Fi: "the MobileGestalt `wifi` answer is false because the address is published too late"

**Verdict: HOLDS, with stronger evidence than the first report gave.**

Attempts to refute it:

1. **"wifi = WifiAddressData" may only be one branch.** That is true.
   - sub_1afa1efd8 first calls sub_1af9f1374, a once-initialized flag.
   - The flag's initializer, sub_1af9f13c4, calls sysctlbyname on a 19-character name, which is `kern.hv_vmm_present`. The flag is (call ok && value != 0).
   - If the flag is 0 (real hardware), the function takes a different path: an MG bool key at 0x1ec296400, then an IOKit or function-pointer check. It does not read the address.
   - If the flag is 1 (virtual machine), it uses WifiAddressData, which needs 6 bytes that are not all zero.
   - wuji sets vmm-present=1. Only backboardd gets 0, through `wuji-vmm-hide=1` (patch 0059). So MobileGestaltHelper and Preferences take the VM branch, which is the branch the report described.
   - Caveat: if vmm-hide is ever extended to MobileGestaltHelper or Settings, the address fix stops mattering for this key.
2. **The official record confirms it independently.** UniXNU/docs/.vitepress/device-records/evb10.toml states: "Settings has a Wi-Fi row only if MobileGestalt's wifi capability is true, and in a virtual machine (vmm-present) it reads that from the property mac-address-wifi0 of /chosen ... MobileGestalt caches the answer". This is the official way, so no guesswork is needed.
3. **The cache is dropped every boot.**
   - The capture console.txt shows `[cryptex os] stage=5 status=0 gestalt-cache=0`, so native_gestalt_cache_drop unlinked the cache file.
   - In the apfs-126 unified log, wifid reports "Could not open ... MobileGestalt.plist: No such file", and MobileGestaltHelper writes a new cache at about 61 s.
   - The address is published at 94.346 s (live log line 2049, "address: made from unique-chip-id"). That is about 33 s after the cache was written, so the cached `wifi` stays false all boot.
4. **Alternative causes tested and rejected:**
   - wifid "Posting hardware failure status in WiFiManagerCreate" at 39.3 s. This happens because en0 does not exist yet. A hardware failure does not remove the row; hiding the row needs requiredCapabilities.
   - '0 MSIs, frames 0'. This was already the case on apfs-117, which scanned.
   - The supplicant exits with 255 every 3 s until the control node exists. Expected.
   - WifiNet.cpp and the DTS wlan node. Identical to sheng.
   - en0 does attach (95.59 s), and wifid creates its device manager.
5. **Possible weak point in the proposed fix:**
   - macDecide() sets `decided` on its first call. If it is called at late-probe (36 s), before the Data addon mounts (37.85 s), it can never pick a factory wlan_mac.bin. That is acceptable only if the address source becomes chip-id-only, as in sheng.
   - Otherwise the device tree (chip-id) and the firmware (factory file) could carry different addresses.
   - Decision: chip-id only, sheng-verbatim. No factory file is staged anyway.

**Fix W (small, low risk):**
- **W1** package/WujiWifiProbe.cpp:
  - Add `extern "C" void wuji_wifi_publish_mac(void)`. It returns unless `wuji_wifi_board_flags() & WUJI_F_WIFI`, then calls the existing publishMac().
  - macDecide(): drop the wlan_mac.bin branch, so it uses chipMac() only (sheng boardMac, WifiProbe.cpp:959). Keep gMac.text for the firmware's wlan_mac.bin request, so the firmware, the device tree and MobileGestalt all agree.
  - The publishMac() call in wifiThread stays. Its getProperty guards make it a no-op.
  - Never log the address.
- **W2** package/LegacyDisplayProbe.cpp, native_legacy_display_late_probe(): call `wuji_wifi_publish_mac()` before the wujiFeatureThread start (36.3 s, before launchd at 37.87 s).
  - It touches no hardware: /chosen unique-chip-id plus two setProperty calls. So the apfs-103/105 "early feature hang" rule does not apply.
- **W3** Add one log line, "wuji wifi: address published early (chosen 1, wlan 1)", with no bytes. Optionally add a BootLog field.

## 2. Bluetooth: "only the kernel half is built; stock bluetoothd sees no device-tree service, takes the VM path, and reports APPLE_VIRTUAL / PoweredOff"

**Verdict: HOLDS.** Checked in the raw logs:
- bt126.txt:10-13: `Unable to match bluetooth service in device tree`, `Not a valid MAC address (all 00s)`.
- bt126.txt:31: `running inside a Virtual Machine, so skipping check`.
- bt126.txt:1157913: `skipping chip initialization`, followed by `Chip APPLE_VIRTUAL ... BlSt PoweredOff`, and clients get `kBluetoothPoweredOffErr`.
- The live 127 console has no `[bluetooth-runtime]` or UART.SK lines.
- build-wuji-legacy-display-27.py:723 builds only qbt_core.c, qbt_linux.c and btqca.c.
- QcaBluetooth native-ios27.md: the patched daemon's "virtual machine check returns false, so chip initialization runs". It also requires `/arm-io/bluetooth` plus a matching IOService named `bluetooth` (transport-encoding 1, speed 3200000 LE32, local-mac-address).
- The stock bluetoothd cannot work under vmm-present=1 whatever the kernel does. The patched daemon is mandatory.

What the BT report missed or got wrong:

1. **Power-on timing; this is the main refinement.**
   - kern.qbt_power_on, which BlueTool reads, returns EBUSY immediately if `bt_ops.power` is NULL, meaning qbt_transport_init has not run (qbt_transport.c:410). Otherwise it waits at most 30 s (line 415).
   - On apfs-126, bluetoothd's "Beginning asynchronous power init" came at 22:45:00.07, about 83 s.
   - wuji's BT feature step starts at 98.3 s, and milestone 3 lands at 118.9 s. 14 `NEXT()` pauses of 1.2 s each (WujiBt.cpp:158) account for about 17 s of the 20.6 s bring-up; qbt_boot itself takes 2.06 s.
   - As planned in the report (transport inside the feature-step worker), the first request would get EBUSY, or wait out 30 s and fail. The user would then see Bluetooth off again.
   - Required:
     - (a) Run qbt_create and qbt_transport_init, and publish the DT/IOService/address, from late-probe, before launchd. This is sheng's order: the worker starts at late-probe and calls qbt_transport_init first (BluetoothProbe.cpp:440-447).
     - (b) The worker then waits for a gate set by the feature thread's "bluetooth" step before touching hardware. This keeps the proven late hardware order: Wi-Fi first, then BT, one WCN owner.
     - (c) Cut the BT `NEXT()` sleep from 1200 ms to 20 ms. Wi-Fi's pacing is about 20 ms, and every BT step passed on apfs-118 and apfs-127. That brings the controller up about 4 s after the step (about 102 s), inside the 83 to 113 s window.
     - (d) If the first request still times out, a Settings toggle after about 110 s must succeed, because the worker keeps a running controller. Record which case happened.
2. **The BT address must also be early.**
   - MobileGestalt caches BluetoothAddress-type answers in the same 61 s cache rebuild.
   - So publish `/chosen/mac-address-bluetooth0` and `local-mac-address` at late-probe as well (sheng publishes before launchd).
3. **Privacy (nit, but against the user's rules):** WujiBt.cpp:716 and :700 print the full BD_ADDR (`ba:c1:...`) to the console, and the console is stored on userdata. Replace this with "address set, matches 1" and no bytes.
4. **The launchd cache composes in one place.**
   - stage-launchd-environment.py (uncommitted, batch 8) re-merges the owner jobs and checks that the result equals IN's cache plus only the EnvironmentVariables.
   - A BlueTool `launchd_job_overrides` entry staged before it would fail that check. Staged after it, the stage would have to re-sign again.
   - Official shape (UniXNU scripts/build-boot-runtime.py:418-424): one `merge_launchd_cache(source, daemons, dest, job_environment, job_overrides)` call. So extend stage-launchd-environment.py to take the BT report's `launchd_job_overrides` and pass them as job_overrides in the same merge, then sign once and append trust once.
5. **Addon size check:**
   - The current gpuaddon.bin is 29.5 MB (addon10/addon11).
   - The 24A446 /usr/sbin/bluetoothd is 13.1 MB, BlueTool built from source is small, and QcaBTType0.dylib is small.
   - Total is about 44 MB, under the 64 MiB NGPUADD2 cap that stage-audio-runtime.py enforces. Keep that check.
6. **The mount patch's context exists.** wuji prints `wifi: service executable mount stage 5 status 0` (live line 651), which is the hunk anchor of sheng-bluetooth-runtime.patch. The gate becomes `PE_parse_boot_argn("wuji-f") & 0x80`, because no wuji xnu patch reads wuji-f yet and the command line is at 991 of 1000 bytes.
7. qbt_transport.c includes skywalk (`os_skywalk.h`) and registers sysctls. It is the same kernel family as sheng (xnu-12377 iOS), so it should link. Apply data_const_strings() to it like the other qbt objects.

## 3. Ordered implementation (one build, one test boot)

**Step 0: Wi-Fi fix W1-W3** (above). About 20 lines, lowest risk, independent of BT.

**Step 1: BT kernel transport** (package/WujiBt.cpp, LegacyDisplayProbe.cpp, build script).
1. build-wuji-legacy-display-27.py:723: add `src/qbt_transport.c`. Keep qbt_geni out; the polled FIFO path stays.
2. WujiBt.cpp:
   - `extern "C" void wuji_bt_early(void)`, gated on 0x80. It publishes the DT/IOService/addresses (port of BluetoothProbe.cpp:240-275, domain "unixnu-bluetooth" FNV, same as WujiBtCore.c's wuji_bt_address).
   - It starts the worker thread: qbt_create, then qbt_transport_init({wake, requestPower}), then it waits on gate `gBtHwGo`.
   - Then the existing bring-up runs, then powerResult(true, e) and sheng's loop (BluetoothProbe.cpp:449-480): power commands, pump, qbt_set_service(qbt_transport_active()), qbt_transport_tx_take into qbt_transmit, qbt_step, and power off on state 3.
   - `wuji_bt_start()` (feature step) only sets gBtHwGo and wakes the worker.
   - Stop swallowing host bytes in qReceive. Set NEXT sleep to 20 ms. Remove the BD_ADDR bytes from the logs.
3. LegacyDisplayProbe.cpp late-probe: call `wuji_bt_early()` next to `wuji_wifi_publish_mac()`.
4. dts/wuji.dts: sheng's bluetooth node (device_type "bluetooth", unixnu,adt-name "bluetooth", transport-encoding <1>, transport-speed <3200000>).
5. BootLog.c: sheng's `[bluetooth proc]` row (bluetoothd/BlueTool start counts), plus `[bluetooth]` power/result.

**Step 2: BT userspace** (host build; Apple binaries come only from the OS image and are never committed).
1. Copy sheng scripts/build-bluetooth-userspace.py verbatim. It runs QcaBluetooth tools/build-userland.py against the OS image's bluetoothd (SHA-256 cfd94854... matches the lock).
2. New scripts/stage-bluetooth-runtime.py, modelled on stage-wifi-runtime.py:
   - addon-add-dir.py for bluetooth-lib (QcaBTType0.dylib) and bluetooth-bin (bluetoothd, BlueTool, QcaBluetooth.runtime marker)
   - trust-append-module.py for their CDHashes
   - write bluetooth-runtime.json with launchd_job_overrides
3. stage-launchd-environment.py: accept `--bluetooth-report`, and pass its overrides as job_overrides in the single merge, as the official build does. Adjust the equality check to "+ env + overrides".
4. Staging order: wifi-runtime, then bluetooth-runtime, then audio-runtime, then launchd-environment. Then check the 64 MiB cap and trust parse.
5. board.toml [payload.runtime]: record bluetooth_tool / bluetooth_target = "ios27" (documentation of the official path). porting.toml: update the bluetooth limits.

**Step 3: mount patch**
- patches/xnu-12377/0071-sheng-bluetooth-runtime.patch, with the gate on wuji-f 0x80. Add it to the series after 0068/0070.

**Step 4: build two images from the same kernel and addon**
- **A:** wuji-f 0x42200af (Wi-Fi, stack, BT).
- **B:** BT bit cleared, 0x422002f. It is identical except that the BT early path, the mount and the worker are skipped.
- Boot A. If A hangs before launchd (the BT early path is new code at late-probe), boot B. B still tests Wi-Fi and audio with no rebuild. RAM boot only, never flash.

## 4. Test signals for boot A, in order

Kernel console, before launchd:
- `wuji wifi: address published early` at about 36 s. This line must come before `load_init_program` (37.9 s).
- The BT publication line (no address bytes) and `qbt transport ready` before launchd.
- `[cryptex os] ... gestalt-cache=0` (the cache was dropped, so it is rebuilt with the new answers).
- `[bluetooth-runtime] library=5/0 executables=5/0`.

Userspace (unified log, decode with logshow-boot.sh):
- 0 lines of `Could not get wifi address`. `MGCache ... Writing new cache` at about 61 s.
- No `Unable to match bluetooth service in device tree`, no `Virtual Machine, so skipping chip initialization`. GetControllerInfo shows a real chip, not APPLE_VIRTUAL.
- `[bluetooth] power=1 result=0` and `[bluetooth proc]` showing bluetoothd started once. Note whether the first kern.qbt_power_on succeeded or timed out (time of BlueTool's read vs. the time of milestone 3).

Kernel, after the step:
- `wuji-f: starting wifi`, then en0 at about 96 s. `starting bluetooth`, then `milestone 3` within about 5 s (no 1.2 s pauses).

User, on the device:
- **Settings > Wi-Fi row present**, with the toggle on after about 96 s; the list shows SSIDs; the user joins by hand. Never ask for or log the password.
- **Settings > Bluetooth** can be turned on and lists nearby devices. If it is off at first, toggle it once after about 110 s and record the result.

## 5. Not in this batch

- Starting Wi-Fi earlier: en0 at about 96 s means the toggle can show "off/hardware failure" until then.
- Wi-Fi MSI on SPI 141.
- qbt_geni DMA for A2DP throughput.
- `audio_system_plugins = []` stays (wuji evidence).
