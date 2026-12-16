# wuji apfs-127: why Bluetooth is off and cannot be used in Settings

## Verdict

The kernel half works: the WCN7860 Peach controller boots its firmware and is left powered at 3.2 Mbaud. The userspace half
from the official path is missing entirely. Settings is showing what Apple's **stock, unpatched** `bluetoothd` reports. That
daemon decides it is running in a virtual machine, skips chip initialisation, reports chip `APPLE_VIRTUAL` and stays
`PoweredOff`. Without a device-tree service or a UART.SK transport it would have nothing to talk to anyway. The daemon is not
crashing or restarting: it ran as one process (pid 86) for the whole apfs-126 boot.

## Evidence

### Kernel (live console apfs-127, `usb-live127.txt`; the apfs-126 and apfs-127 captures match)
- `wuji-f: starting bluetooth` at 98.3 s.
- QCA Product 0x21, SOC 0x40210200, rampatch `brhbtfw20.tlv` (299212 bytes) and NVM `brhbtnv20.bin` (13818 bytes) downloaded.
- `qbt_boot 3200000 baud -> 0 ... state 2`, `HCI BD_ADDR xx:xx:xx:xx:xx:xx, matches`, and
  `milestone 3 -> 0 at 3200000 baud (rx 739 bytes, host 28 bytes ...); controller left powered` at 118.9 s.
- There are no `[bluetooth-runtime]` rows, no UART.SK/transport lines and no `[bluetooth proc]` row (wuji's BootLog.c lacks
  that row). The only bluetoothd trace in the kernel log is `native-dataprotect: /private/var/mobile/tmp/com.apple.bluetoothd
  created` at 60.2 s. That is the stock job starting, about 40 s before the controller is even powered.

### Stock bluetoothd (apfs-126 unified log, boot 2a333430; decoded to scratchpad/bt126.txt)
- `marconi-bt: Unable to match bluetooth service in device tree.` / `bluetooth: Unable to match bluetooth service in device
  tree.` / `Not a valid MAC address (all 00s).` This is because there is no `/arm-io/bluetooth` node, no `local-mac-address`
  and no `bluetooth` IOService.
- `Bluetooth is running inside a Virtual Machine, so skipping check for Bluetooth available`, then
  `Beginning asynchronous power init` and `Bluetooth is running inside a Virtual Machine, so skipping chip initialization`.
  The cause is `kern.hv_vmm_present` = 1 (wuji-vmm-hide hides it only from backboardd, patch 0059). QcaBluetooth
  native-ios27.md lists "the daemon's virtual machine check returns false" as one of the adapter's patches.
- `HCI Transport is set to H4BC`, `Failed to determine ControllerChipset type.`
- `GetControllerInfo: BlSt PoweredOff, DcsS Off, Chip APPLE_VIRTUAL, FrmV v0, ... HCIT UART, LMPv 0 (Unknown)`. This is
  exactly what Settings shows: "off", with no working toggle.
- Clients (audioaccessoryd for ShengAudioDevice, SpringBoard, rapportd) get `kBluetoothPoweredOffErr 'Bluetooth off'`.
- There are 1210 lines, all from `bluetoothd[86]`, so there was no restart. There are no BlueTool lines at all: the stock
  BlueTool was never asked to boot a chip.

### Stock binary matches the adapter's lock
- `/usr/sbin/bluetoothd` on the 24A446 system image (043-68950-668.dmg, already mounted read-only by another session at
  scratchpad/mnt-ncm) has SHA-256 `cfd94854d0a2efd3ca4a2de6e55349f43fd0d274a4b8bfa9937f29d9f7208cb1`. That is exactly the
  hash QcaBluetooth native-ios27.md locks to, so `tools/patch-ios27.py` applies without relocation. The image also has
  `com.apple.BlueTool.plist` and `com.apple.bluetoothd.plist` launch daemons (the official runtime keeps both jobs).

## What wuji has against the official pieces (bluetooth.md, native-ios27.md, UniXNU-sheng 639d6a0)

| Official piece | sheng | wuji-align | Status |
| --- | --- | --- | --- |
| qbt core + btqca bring-up | BluetoothProbe.cpp | WujiBt.cpp (polled FIFO, SPMI BT_EN) | OK, milestone 3 |
| GENI DMA/IRQ `qbt_geni.c` | built | not built (FIFO polled) | optional for first light |
| **`qbt_transport.c` (UART.SK pipe, `kern.qbt_boot`, `kern.qbt_power_on`, `kern.qbt_firmware`)** | built (build-qca-bluetooth.py: core, linux, geni, transport, btqca) | **not compiled**: build-wuji-legacy-display-27.py:723 compiles only qbt_core.c, qbt_linux.c, btqca.c; WujiBt.cpp:566 says "no UART.SK transport in this milestone"; `qReceive` swallows host bytes | **missing** |
| Worker loop: `qbt_transport_init`, power requests (`powerOn`/`powerOff`/`qbt_transport_power_result`), `qbt_set_service(active)`, pump and transmit | BluetoothProbe.cpp:440-480 | one-shot milestone function, controller just left on | **missing** |
| DT node `bluetooth { device_type="bluetooth"; compatible; unixnu,adt-name="bluetooth"; transport-encoding=<1>; transport-speed=<3200000>; }` | dts/sheng.dts:17-24 | dts/wuji.dts has only `wlan` | **missing** |
| `local-mac-address` + `/chosen/mac-address-bluetooth0` + `IOService` named `bluetooth` | BluetoothProbe.cpp:255-275 | address computed (WujiBtCore.c, logged xx:xx:xx:xx:xx:xx) but not published (WujiBt.cpp:590 "needs the bluetooth DT node") | **missing** |
| `payload.runtime.bluetooth_tool = "scripts/build-bluetooth-userspace.py"`, `bluetooth_target = "ios27"` | board.toml:80-81 | not set; `[payload.runtime] enabled = false`, no bluetooth keys; no `scripts/build-bluetooth-userspace.py` | **missing** |
| Signed patched `bluetoothd` (hash-locked), BlueTool (built from QcaBluetooth userland/BlueTool.c), `QcaBTType0.dylib` | built from the OS image by QcaBluetooth tools/build-userland.py | not staged | **missing** |
| BlueTool launchd override (UserName, EnableTransactions, EnablePressuredExit, ThrottleInterval) in the one merged signed launchd cache | build-boot-runtime.py:417-448 | wuji's scripts/stage-wifi-runtime.py merges only the Wi-Fi job (its docstring already notes Bluetooth overrides belong in the same cache) | **missing** |
| Kernel mount patch `sheng-bluetooth-runtime.patch` (`/private/var/ngpu/bluetooth-lib` over /usr/lib, `bluetooth-bin` over /usr/sbin, `[bluetooth-runtime] library=5/0 executables=5/0`) | patches/xnu-12377 | not in wuji's series (0062 mounts only xpc and wifi-bin) | **missing** |
| Firmware on Data `firmware/qca` | stage-bluetooth-firmware.py | present (QcaBtFirmware.c reads it; download works) | OK |
| AppleKeyStoreState for pairing keys | aks | `aks=1 aks-sls=3` | OK (keychain -25300 is "not found", expected on a fresh install) |
| `[bluetooth proc]` BootLog row | BootLog.c:1818 | absent | nice to have |
| `audio_system_plugins = ["BTAudioHALPlugin.driver"]` | yes | `[]` on purpose (0068 union already shows the OS copy; a second copy spun audiomxd, apfs-125) | keep wuji's choice (evidence-based) |

## Fix, official components first

1. **Kernel transport (QcaBluetooth, unchanged):** add `src/qbt_transport.c` to the wuji build next to qbt_core/qbt_linux/btqca
   (build-wuji-legacy-display-27.py:723). Rewrite the end of WujiBt.cpp as sheng's worker (BluetoothProbe.cpp:440-480): call
   `qbt_transport_init({ctx, wake, requestPower})` before the first power-on, report `powerResult` after milestone 3, and then
   loop forever. The loop serves `bt.power_request` (powerOn/powerOff with WujiWcnPower tickets), applies
   `qbt_set_service(qbt_transport_active())`, pumps the RX FIFO into qbt and sends `qbt_transmit` bytes. Stop counting
   host bytes in `qReceive`; the core hands them to the transport. Keep wuji's SPMI BT_EN, polled FIFO and RPMh path.
   Polled FIFO with RFR flow control is enough for HCI and scanning. Move to `qbt_geni.c` (SE DMA, SPI 587, IBS wake
   TLMM 27, stream 0x4c3) afterwards for A2DP throughput, as porting.toml's next_action already says.
2. **Publish the controller:** add sheng's `bluetooth { ... }` node to dts/wuji.dts (`compatible = "qcom,peach-bt"` or
   wcn7850-bt; adt-name, transport-encoding <1>, transport-speed <3200000>). Port BluetoothProbe.cpp:255-275 into WujiBt.cpp
   to set `local-mac-address` on the node and `mac-address-bluetooth0` on /chosen, then register an `IOService` named
   `bluetooth` with the same properties. Do this before launchd starts bluetoothd, i.e. in the early feature thread, not
   after the 20 s bring-up. bluetoothd's "Unable to match bluetooth service in device tree" goes away with this step.
3. **Userspace (official tools, Apple binaries only from the OS image, nothing committed):** copy sheng's
   `scripts/build-bluetooth-userspace.py` verbatim. It runs QcaBluetooth `tools/build-userland.py --bluetoothd
   <os>/usr/sbin/bluetoothd --os ios27` (patch-ios27.py, build-type0.py, build-bluetool.py) plus stage-bluetooth-firmware.py.
   Then extend wuji's hand path the way stage-wifi-runtime.py does the Wi-Fi one: run it into the work dir, add
   `bluetooth-bin` and `bluetooth-lib` (and the firmware prefix) with addon-add-dir.py, and merge the `com.apple.BlueTool`
   `launchd_job_overrides` into the **same** merged, signed launchd.plist as the Wi-Fi supplicant
   (`runtime.merge_launchd_cache(..., overrides)`). Append the new CDHashes (patched bluetoothd, BlueTool, QcaBTType0.dylib,
   the cache's detached signature) with trust-append-module.py. Record `bluetooth_tool = "scripts/build-bluetooth-userspace.py"`
   and `bluetooth_target = "ios27"` under `[payload.runtime]`, as was done for audio. Prerequisite: the hash
   cfd94854... matches the lock, which is already checked.
4. **Mount it:** add `sheng-bluetooth-runtime.patch` to patches/xnu-12377/series. Gate it on wuji-f 0x80 instead of
   `bluetooth=1`, because the command line is at 991 of 1000 bytes and `bluetooth=1` does not fit. Expect
   `[bluetooth-runtime] library=5/0 executables=5/0` on the console.
5. **Verify** (bluetooth.md section 6): console `[bluetooth-runtime] ... 5/0`. Unified log: bluetoothd no longer says
   "Virtual Machine ... skipping chip initialization", and `GetControllerInfo` shows a chip other than APPLE_VIRTUAL with
   `LMPv 14`. `kern.qbt_boot` reads 2. bluetoothd starts once (add sheng's `[bluetooth proc]` row to BootLog.c). Then
   switch Bluetooth on in Settings and scan. Run `check-bluetooth-platform.py`, `check-bluetooth-shared.py` and
   `check-wcn-power.py` from sheng against the wuji tree.

## Not the cause (ruled out)
- Controller and firmware: milestone 3 succeeds at 3.2 Mbaud and the BD_ADDR round-trips.
- A bluetoothd crash loop: one pid for the whole boot, with no exits.
- Hiding the VMM from bluetoothd (wuji-vmm-hide style) is not a shortcut. The stock daemon would then try Apple-chip boot
  through BlueTool and the Apple vendor-command path. The official adapter instead routes the controller to type 0 and
  supplies QcaBTType0 capabilities, so the patched daemon is required.

## Effort
Medium. Steps 1 and 2 are kernel work (about 150 lines in WujiBt.cpp, ported from sheng, plus the DT node). Steps 3 and 4 are
staging and patch reuse from sheng. One boot to validate, which can be batched with the next Wi-Fi image.
