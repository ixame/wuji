# Bluetooth userspace path (settings-bt.md + plan refinements a-d)

This is the official sheng/QcaBluetooth path, gated on wuji-f 0x80. Nothing has been committed, booted or run over adb.

- Worktree: ~/code/unixnu/wuji-align
- Addon: <scratchpad>/addon13 (built from addon11)

## Kernel side
- **package/WujiBt.cpp**
  - Defines sheng's `native_bluetooth_stats[32]` and `native_bluetooth_processes[4]`. These turn on BootLog's existing rows: [bluetooth], [bluetooth uart], [bluetooth stack] and [bluetooth proc]. The [bluetooth proc] row comes from the processWatch thread (proc_iterate every 2 s).
  - `wuji_bt_early()` runs from the late probe, right after `wuji_wifi_publish_mac()` and before launchd. It touches no hardware. In order it does:
    - `publish()`, a port of sheng's address(): the BD address from unique-chip-id, written to /chosen mac-address-bluetooth0 and to /arm-io/bluetooth local-mac-address;
    - creates an IOService named "bluetooth" with sheng's properties, attached to the platform expert;
    - calls `qbt_create` and `qbt_transport_init({wake, requestPower})`, so kern.qbt_power_on queues requests instead of returning EBUSY;
    - starts the worker and processWatch threads.
  - `wuji_bt_start()` is the feature step. It sets gHardware so the worker may touch the hardware (it still waits for touch as before).
    - The worker then runs powerOn (resources once, WCN vote, BT_EN cycle, then controller()) and calls `powerResult(true,e)` → `qbt_transport_power_result`. The first success registers com.apple.uart.sk.bluetooth.
  - The worker loop is sheng's, with polling in place of interrupts:
    - power requests (CAS 1 = on, 2 = off), each answered through powerResult;
    - `qbt_set_service(qbt_transport_active())`;
    - RX through `qPump` → qReceive → `qbt_transport_receive`;
    - `qbt_transport_tx_take` → `qbt_transmit`, then `qbt_step`;
    - power off 0.5 s after bluetoothd closes the transport, or on qbt state 3.
    - Poll interval: 1 ms while serving, 10 ms otherwise, bounded by the TX wire time and qbt_deadline.
  - NEXT pauses are now 20 ms (were 1.2 s).
  - The BD address is never logged. The old "BD address %02x..." line is removed, and the BD_ADDR read-back now logs only "matches the address set %d".
  - The new strings are in __DATA_CONST through WUJI_LOG or the DC attribute.
- **package/WujiBt.h**: declares `wuji_bt_early` and updates the comments.
- **package/LegacyDisplayProbe.cpp**: declares `wuji_bt_early()` and calls it after `wuji_wifi_publish_mac()`.
- **dts/wuji.dts**: adds sheng's `bluetooth` node (compatible qcom,peach-bt, transport-encoding 1, transport-speed 3200000).
  - I compiled it with dtc and devicetree.py: the ADT gets transport-speed = 00 d4 30 00 (LE32 3200000), which is what publish() checks.
- **scripts/build-wuji-legacy-display-27.py**: adds src/qbt_transport.c to the qbt loop (bsd recipe, data_const_strings).
- **patches/xnu-12377/0071-sheng-bluetooth-runtime.patch** (appended to `series` after 0070): sheng's mount, gated on wuji-f 0x80.
  - Mounts /private/var/ngpu/bluetooth-lib over /usr/lib (visible dyld, own QcaBTType0.dylib) and bluetooth-bin over /usr/sbin (visible notifyd, own QcaBluetooth.runtime). Offset 0x600.
  - Prints "[bluetooth-runtime] library=%d/%d executables=%d/%d".

### Checks
- **WujiBt.cpp**: compiled clean with the build flags (IOPlatformExpert.cpo recipe, -Wall -Wextra -Werror) and also with printf format checking.

  | Section | Before | After |
  |---|---|---|
  | __TEXT,__text | 15320 | 19296 |
  | __DATA_CONST | 3869 | 4245 |
  | __DATA common+bss | 48 | 332 |

  There is no __cstring.
- **LegacyDisplayProbe.cpp**: clean, +4 bytes of text, and the same 13 existing -Wsign-conversion warnings.
- **qbt_transport.c** (bsd recipe and qbt flags): rc 0; the only warnings are in xnu's mbuf.h.
  - Sections: text 7060, __DATA,__data 16672 (the FIFOs), __DATA,__const 552, __lock_grp 328, bss+common 72, __literal16 16, __BOOTDATA 224. __cstring (530) moves to __DATA_CONST.
  - Measured room: __DATA ~96 KiB, TEXT_EXEC+KLD 64 KiB, __TEXT ~77 KiB. All of these fit.
- **Undefined symbols** of both objects: all are defined in the kernel or in the new objects.
  - lck_*_startup_init, sysctl_register_oid_early and proc_iterate are private-extern in xnu and are already linked by WujiAudioPas.o, BootDiagExport.o and WujiUiProbe.o.
- **Full kernel series**: sw-bt-series.sh applies all 147 patches (arm64e arch + pre-os + os + device, including 0071) to pristine xnu ac9718f.
- **kern_exec.c with 0071**: compiled with its own recipe, no warnings on the new lines.

## Userspace (Apple binaries come only from the OS image into the scratch addon, never into git)
- **scripts/build-bluetooth-userspace.py**: a verbatim copy of sheng's (cmp identical).
- **scripts/stage-bluetooth-firmware.py**: wuji's own, with the same CLI.
  - Reads firmware/bluetooth/manifest.json and checks size and SHA-256.
  - Prefix comes from BluetoothFirmware.h ("firmware/qca"). Source is ~/code/unixnu/captures/wuji-fw/bt.
  - Has no download source (--fetch is accepted but fetches nothing). Writes bluetooth-firmware.json.
- **scripts/stage-bluetooth-runtime.py IN OUT --os-image**: build-boot-runtime.py's Bluetooth path (lines 388-409) for a hand-built addon.
  - Runs the tool against the mounted OS image and checks the hash lock (cfd94854...).
  - Runs addon-add-dir with the report's directories, then the checks: entries outside the BT prefixes unchanged, firmware bytes identical, no private Wi-Fi inputs.
  - Verifies addon_hashes and CDHashes, then appends trust.
  - Writes bluetooth-service.json and bluetooth-runtime.json.
- **scripts/stage-launchd-environment.py**: gains --bluetooth-report (default IN/bluetooth-service.json).
  - One merge_launchd_cache(OS cache, IN's daemons, env, overrides) call, then sign_launchd_cache.
  - Allows an empty environment when there are overrides.
  - The equality check now allows only the selected keys of the selected jobs to change. An earlier selection that is no longer wanted reverts to the stock job and is reported.
- **board.toml [payload.runtime]**: adds `bluetooth_tool = "scripts/build-bluetooth-userspace.py"` and `bluetooth_target = "ios27"`.
  - Removes the MallocStackLogging table (audiomxd; the measurement is over).
- **porting.toml** bluetooth area: updated paths, configuration (runtime and userspace), procedure (expected lines), limits and next_action.

### addon13 (built: addon11 → addon13-bt → addon13)

| Check | Result |
|---|---|
| Size and header | gpuaddon.bin 34,533,368 bytes (< 64 MiB), NGPUADD2 header size == file size |
| File count | 99 (was 95) |
| New files | bluetooth-bin/{BlueTool, bluetoothd, QcaBluetooth.runtime}, bluetooth-lib/QcaBTType0.dylib |
| Changed files | xpc/launchd.plist and .sig only. firmware/qca/brh* was already in addon11 with identical bytes. |
| Trust | owner-trust.bundle has 6 modules: addon11's 5 plus one appended module, rebuilt so it matches the official single append. All modules are version 2, ascending, <= 128. |

- Appended module (4 CDHashes):
  - bluetoothd 88dbfea32cc74958deb1c568d807476b763ebd9f (patched from the OS's bluetoothd, SHA-256 cfd94854...)
  - BlueTool b56e3a0f0b5d6f6c9eab5947b552951212e49241
  - QcaBTType0.dylib db4f26b741e74b3598f420434c32182bce424b34
  - launchd cache 081cad1678bca3cbbc64fcb6717520881a2bb3b2 (signed, detached)
- The merged cache has 715 OS jobs plus org.unixnu.wifi.supplicant.
  - The only OS job that differs from stock is com.apple.BlueTool: UserName root, EnableTransactions true, EnablePressuredExit false, ThrottleInterval 3.
  - No job carries the MallocStackLogging environment; the string appears only in stock jobs' own keys.
  - audiomxd is stock.
- No wlan_mac or join.txt files.
- Work products are under addon13/work and addon13-bt/work (scratch only).

## Boot (needs wuji-f 0x80 plus Wi-Fi's 0x2 as before, the addon13 pair, and a kernel built from this tree)
Expected console and BootLog lines, in order:
1. Before load_init_program (~36 s):
   `wuji bt: before launchd: address 1, chosen 1, node 1, service 1; transport 0`
   - node 0 or service 0 means the bluetooth DT node is missing or has the wrong transport properties.
   - address 0 means no unique-chip-id.
2. `[bluetooth-runtime] library=5/0 executables=5/0` (the 0071 mount stages; before it come 0062's wifi/xpc lines).
3. Around 76-90 s, BlueTool (root) reads kern.qbt_power_on: `[bluetooth stack] power=1 ...`. The request stays queued; there is no console line.
4. `wuji-f: starting bluetooth` (about 103 s), then `wuji bt: hardware step (power request 1 queued)`.
5. The existing bring-up lines (supply votes, BT_EN, the qca<6> download), then:
   `wuji bt: milestone 3 -> 0 at 3200000 baud (...); serving bluetoothd`
6. `[bluetooth sk] ctl_register com.apple.uart.sk.bluetooth error=0 firmware=... speed=3200000`, then
   `[bluetooth] power=1 result=0 baud=3200000` (a second identical line answers the queued request).
7. `[bluetooth sk] connect ...`, `... channel spec ...`, `... TIOCSETA ... accepted`, then `wuji bt: bluetoothd has the transport`.
8. BootLog:
   - `[bluetooth] 2 ...`, with step 11 and powered|service = 3;
   - `[bluetooth stack] power>=1 state>=1 connect>=1 channel>=1`;
   - `[bluetooth proc] bluetoothd=<pid>/1 BlueTool=<pid>/1` (a count above 1 means a restart loop).
9. Unified log:
   - BlueTool: "script boot result 0";
   - no "Unable to match bluetooth service" and no "Virtual Machine ... skipping chip initialization";
   - Settings > Bluetooth shows the switch on and a scan.

Failure signs:
- `[bluetooth] power=1 result=-5`: resources or BT_EN failed. Check `wuji bt:` step lines and stats [14] = 100+step.
- `power off in 0.5 s` with no reconnect: bluetoothd gave up.
- BlueTool "script boot result 35": the 30 s kern.qbt_power_on wait expired before the step.

## Gaps
- Unbooted. Re-power after an off (the second powerOn: BT_EN cycle at 115200, then the 3.2 M switch) has never run on hardware.
- Timing window (d): BlueTool's request at about 76-90 s must be answered within 30 s, by about 103-106 s.
  - If BlueTool asks earlier than ~73 s, it times out. bluetoothd's retry is then the path. If it does not retry, a Settings toggle should be.
  - If the wait expires, power_pending stays set until the worker's result, so a later request first sees EBUSY.
- If the controller falls back to 115200, info.baud is 115200. TIOCSETA's speed match then follows bt_sk_speed, so bluetoothd must ask for 115200 too, which is untested.
- __DATA grows by about 17.6 KB (qbt_transport FIFOs). The headroom was measured on the last built kernel.json, before batch 8 audio's objects. No full kernel build or link was run here.
- Image A/B (0x422002f) was not touched. RX is polled (no UART IRQ or IBS), which is enough for HCI and scanning but not tuned for A2DP.
