# wuji apfs-127: why Settings has no Wi-Fi row

## Answer in one line

The Wi-Fi radio works. On iPadOS 27 the Settings Wi-Fi row depends on the MobileGestalt answer `wifi`. That answer is true only when MobileGestalt can read a Wi-Fi MAC address.

wuji writes the MAC address into the device tree too late, at about 94 s, when the Wi-Fi stack starts. MobileGestaltHelper builds its per-boot cache at about 61 s and finds no address, so `wifi` is cached as false for the whole boot. Settings then leaves out the Wi-Fi row.

sheng writes the same properties at kernel start, before launchd, so this never happens there.

## 1. What makes the row appear (24A446, from the dyld cache in ipsw-24A446)

- **Settings filters its rows by `requiredCapabilities`.** Preferences.framework strings include `requiredCapabilities` and `requiredCapabilitiesOr`, and PSCapabilityManager has its own `PS*Capability` keys. Any other key goes to MobileGestalt, so the root Wi-Fi row (`prefs:root=WIFI`) depends on the MobileGestalt key `wifi`.
- **How libMobileGestalt computes `wifi`:**
  - The key's obfuscated name `mtHZd1H8XJ2DMVtNVUSkag` is at 0x1afa6a76b. Its table entry at 0x1ec26e120 points to the function 0x1afa1efd8.
  - That function calls the WifiAddressData helper (0x1afa25fd0).
  - It returns **true only if that data is at least 6 bytes and not all zero.**
- **Where WifiAddressData (0x1afa25fd0) looks, in order:**
  1. syscfg `WMac`, if MobileGestalt says syscfg is present.
  2. `IODeviceTree:/chosen` property `mac-address-wifi0`.
  3. The `local-mac-address` property of the IODeviceTree node `sdio`, then `wlan`, then `marconi-wifi`.
  4. Otherwise it logs "Could not get wifi address".
- **What does not matter for the row:** IO80211 classes, en0, wifid state and the DT node's mere presence. (The IO80211/SIOCGIFMEDIA path is what wifid and the Settings Wi-Fi *state* watcher use, see below.)
- **The row's on/off value:** `+[PSSystemConfigurationDynamicStoreWifiWatcher wifiEnabled]` and `findKeysAirPortState:` give it. They take the SCDynamicStore interface list and keep interfaces whose `SIOCGIFMEDIA` reply (0xc02c6938) says `IFM_IEEE80211`. WifiNet.cpp already answers that correctly: `IFM_IEEE80211 | IFM_AUTO`.

## 2. What wuji does instead (evidence)

### When the address is published
- `package/WujiWifiProbe.cpp` `wifiThread()` calls `publishMac()` only after `findFirmware()` succeeds. That path is:
  - `wuji_wifi_probe` → `wujiFeatureStep(kWifi, …)`
  - in the staged `wujiFeatureThread` (`package/LegacyDisplayProbe.cpp`, after 15 s + 40 s of sleeps and earlier steps).
- `macDecide()` first waits for the Data addon's `wlan_mac.bin`. That file is never staged (porting.toml), so it falls back to `chipMac()` from `/chosen/unique-chip-id`.
- On the live apfs-127 console (`usb-live127.txt`):
  - launchd starts at 37.87 s
  - `wuji-f: starting wifi` at 92.8 s
  - `address: made from unique-chip-id` at 94.346 s, which is when publishMac runs
  - en0 attaches at 96.009 s

### What MobileGestalt saw (apfs-126 unified log, same image family, en0 at 95.6 s)
I decoded the log with `logshow-boot.sh … 2a333430`.

- `MobileGestaltHelper: MGCache was not valid. Writing new cache.` at 22:44:38.40, about 61 s kernel time. The cache file was deleted at boot (`[cryptex os] … gestalt-cache=0` means removed).
- `(libMobileGestalt.dylib) Could not get wifi address` appears 313 times, from 22:44:37.78 to 22:45:08.33. The processes are MobileGestaltHelper, cloudd, akd, lsd and SpringBoard. MobileGestaltHelper logs `asked question … q = WifiAddressData` / `WifiAddress`.
- The messages stop after 22:45:13.006, which is 95.59 s, `kevent: intf=en0 event=if_attached`. That is the moment the DT got the address, but the cache was already written with no address.

### Comparison with sheng
- sheng 639d6a0 `package/WifiProbe.cpp` `wifiThread()` calls `publishMac()` **first**, before any hardware access.
- `sheng_wifi_probe()` starts it from `native_legacy_display_late_probe()`, which runs in the kernel before launchd.
- sheng's `boardMac()` is unique-chip-id only, so it never waits for Data.
- Result on sheng: the address is in the DT before MobileGestaltHelper's first rebuild, `wifi` is true, and the row shows. The device record says "Settings can toggle Wi-Fi and list SSIDs."

### Everything else matches sheng
- `package/WifiNet.cpp` is byte-identical to sheng 639d6a0:
  - IO80211Controller and IO80211Interface classes
  - `IOInterfaceType` set to IFT_ETHER, `IO80211InterfaceRole` set to Infrastructure
  - `SIOCGIFMEDIA` answered with IEEE80211
  - `wifi-aj` defaults to 0, so Settings/wifid owns the join
- `WifiScan*.h` and `WifiLogExport.h` are identical. Only `WifiFirmware.h` differs (Peach paths).
- `dts/wuji.dts` exports `wlan { unixnu,adt-name = "wlan"; }` as sheng does. wifid's launchd condition passes and wifid runs.
- The supplicant userspace (0894c3a) runs: control owner 1.

### Side effect
wifid's private-MAC code (WFMacRandomisation) also reads WifiAddressData. sheng's own comment says wifid "aborts a join without it". So a cached empty WifiAddressData can also break joining in the same boot, even if the row appeared.

## 3. Is the stack up on this live boot? Yes.

| Counter | Meaning | Normal? |
|---|---|---|
| `0 MSIs so far, vectors seen 0` | MSI never reaches SPI 141 (iMSI status 0x7c, "no MSI on SPI 141 in 10 s … polling"). The worker polls (about 25k rounds / 30 s, about 4% busy, about 1.3 s CPU per 30 s). | Same on every boot apfs-117 … 127, including apfs-117 where scans worked. This is a known limit (porting.toml: MSI through Gunyah unproven). It costs power and latency. It is not why the row is missing. |
| `frames 0 interrupts 0` | No received data frames to the stack (not associated) and no MSIs. | Expected while there is no association. |
| `control owner 1 opens 1 closes 0 last 3 status 8` | The supplicant holds the control channel. The last command was `NW_CONTROL_GET_BSS` (3) and it returned `NW_CONTROL_NOT_FOUND` (8) (Ath12kWifi `include/nw_control.h`). | Normal: the end of the BSS list after a scan. Earlier `last 8 status 0` was SET_PORT OK. |

### Live proof the radio and the Apple80211 path work
- Firmware is loaded and WMI is up.
- en0 is up at 96.0 s (`a6:ef:…`, locally administered).
- wifid opened the network stack and issued 303 Apple80211 ioctls:
  - ENOENT for `CURRENT_NETWORK` (103) while not associated. This is normal.
  - EOPNOTSUPP for the same optional types sheng leaves out.
- At 301.6 s and 314.8 s a scan returned 13 and then 18 BSS across 2.4 GHz and 5 GHz (−25 to −89 dBm).

Compared with apfs-124, en0 comes up at the same point (95.6 s there, 96.0 s here). The only new thing on 127 is that something interactive asked for a scan.

## 4. Missing pieces and official-first fix

1. **Publish the Wi-Fi address at kernel start, as sheng does** (the required fix).
   - Add `extern "C" void wuji_wifi_publish_mac(void)` to `package/WujiWifiProbe.cpp`. It calls `chipMac()` (sheng `boardMac`, unique-chip-id FNV-1a) and sets:
     - `/chosen` `mac-address-wifi0`
     - `/arm-io/wlan` `local-mac-address`
   - Call it from `native_legacy_display_late_probe()` when `wuji_wifi_board_flags() & WUJI_F_WIFI`, before the feature thread starts. That is before launchd at 37.9 s.
   - Keep the later `publishMac()`. Its `getProperty` guard makes it a no-op.
   - Make `macDecide()` use the same unique-chip-id address, i.e. sheng's `boardMac` exactly. This drops the preference for an unstaged Data `wlan_mac.bin`, so the DT, MobileGestalt and the firmware (`wlan_mac.bin` served from `gMac.text`) always agree.
   - The factory file is never staged, so this changes nothing in practice. It also avoids carrying the factory identity.
2. **No other change is needed for the row.** The MobileGestalt cache is deleted every boot (`gestalt-cache=0`), so the next boot rebuilds `wifi`, WifiAddressData and WifiAddress with the address present.
3. **Optional, separate: start Wi-Fi earlier.** sheng starts it at late-probe. wuji waits about 92 s in the staged feature thread. Until en0 exists (96 s) the row would show but wifid has no interface. Starting earlier moves en0 forward. The DMA arena is already reserved early (116f4cb).
4. **Separate limit: MSI on SPI 141 still not delivered.** Polling works but costs CPU.

### Verification for the next boot
- Kernel log: one new line, `wifi: address in the device tree before launchd` (do not log the address).
- Settings: the Wi-Fi row is visible, Off/On follows wifid, and Settings > Wi-Fi lists the scanned SSIDs. The user picks the network and types its password on the device.
- Unified log (diag export): zero `Could not get wifi address`, and `MGCache … Writing new cache` comes after the address line.

## Note for Bluetooth (another task)
- `dts/wuji.dts` has no `bluetooth` node. sheng's has one: `device_type = "bluetooth"`, `transport-encoding = <1>`, `transport-speed = <3200000>`, `unixnu,adt-name = "bluetooth"`.
- Apple's j820ap DT has `/arm-io/bluetooth` with `local-mac-address` and `transport-encoding`.
- Worth checking next to the UART.SK transport question.

## Files
- ~/code/unixnu/wuji-align/package/WujiWifiProbe.cpp (publishMac 504, macDecide 478, wifiThread 830-852, wuji_wifi_probe 888)
- ~/code/unixnu/wuji-align/package/LegacyDisplayProbe.cpp (native_legacy_display_late_probe 651, wujiFeatureThread staging)
- ~/code/unixnu/wuji-align/package/WifiNet.cpp (= sheng 639d6a0)
- ~/code/unixnu/refs/UniXNU-sheng/package/WifiProbe.cpp (boardMac 959, publishMac 984, wifiThread 1669, sheng_wifi_probe 1700)
- Decoded logs: <scratchpad>/ul126-wifi.txt, <scratchpad>/ul126-mgwifi.txt
- Disassembly: <scratchpad>/mg.s (libMobileGestalt), <scratchpad>/prefs.s (Preferences.framework)
