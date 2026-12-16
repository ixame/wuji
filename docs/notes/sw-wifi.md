# sw-wifi: Wi-Fi address before launchd (Settings Wi-Fi row), step W1-W3 of settings-plan.md

Worktree ~/code/unixnu/wuji-align (uncommitted, on top of batch 8). Originals: <scratchpad>/sw-wifi-orig/

## Change
package/WujiWifiProbe.cpp
- Address code is now sheng 639d6a0 package/WifiProbe.cpp:959-982 verbatim (only K() around literals): boardMac() = /chosen
  unique-chip-id FNV-1a, locally administered unicast; macFile() = static "address=..." text for the firmware's wlan_mac.bin.
  Removed: gMac struct, hexval, parseMac, chipMac, macDecide and the Data wlan_mac.bin preference (never staged; at late probe
  the Data addon is not mounted, so it could only split DT vs firmware). DT, MobileGestalt (WifiAddressData) and firmware
  (pFwGet "wlan_mac.bin" -> macFile, never reads Data) now always carry the same address.
- publishMac() returns a bit mask (1 /chosen mac-address-wifi0, 2 /arm-io/wlan local-mac-address) of properties that hold the
  address afterwards; getProperty guards kept, so the later call in wifiThread (stack mode, after findFirmware) is a no-op.
- New extern "C" void wuji_wifi_publish_mac(void): returns unless wuji_wifi_board_flags() & WUJI_F_WIFI (0x2, as sheng publishes
  for any wifi stage), then publishMac() and one WUJI_LOG line, no address bytes:
    "wuji wifi: address published before launchd (chosen %u, wlan %u)"
  No hardware access (DT reads/writes only), so the apfs-103/105 early-feature-hang rule does not apply.
- Header comments updated (firmware bullet, wifiThread comment).
package/LegacyDisplayProbe.cpp
- extern declaration; native_legacy_display_late_probe() calls wuji_wifi_publish_mac() right after wuji_usb_xdci_start() and
  before the wujiFeatureThread start (late probe ~36 s, launchd 37.9 s, MobileGestaltHelper cache rebuild ~61 s).

No new boot args (gated on wuji-f 0x2), no new __TEXT strings, no log of the address.

## Compile check (cc1.py, build flags: IOPlatformExpert.cpo recipe, -Wall -Wextra -Werror ...)
- WujiWifiProbe.cpp (-I Ath12kWifi/include -I package): clean; also clean with -DWUJI_WIFI_FORMAT_CHECK (printf format checking).
- LegacyDisplayProbe.cpp: clean; same 13 pre-existing -Wsign-conversion warnings as the original (none new).
- Objects: <scratchpad>/sw-wifi-obj/ (*.orig.o = before)
- Section deltas (new - old):
  WujiWifiProbe.o: __TEXT,__text 17384 -> 16484, __TEXT,__literal16 128 -> 0, __DATA,__bss 1333 -> 1309,
                   __DATA_CONST,__const 3026 -> 2973; no __TEXT,__cstring.
  LegacyDisplayProbe.o: __TEXT,__text +4 bytes; __cstring/__DATA unchanged.
  Net: kernel __TEXT and __DATA shrink.
- Verified: boardMac + macFile diff against sheng is empty apart from K(); publishMac differs only in the returned mask and
  wuji's existing missing-wlan-node warning.

## Next-boot signals
- Console before load_init_program: "wuji wifi: address published before launchd (chosen 1, wlan 1)".
  chosen 0 = no unique-chip-id (row will still be missing); wlan 0 = no /arm-io/wlan (dts wlan node) plus the nw warning.
- The old line "wifi: address: made from unique-chip-id" is gone (the stack-time publish is now a silent no-op).
- Unified log: zero "Could not get wifi address"; Settings shows the Wi-Fi row.
- Caveat (plan 1.1): the row answer depends on vmm-present=1 for MobileGestaltHelper/Preferences; if wuji-vmm-hide is ever
  extended to them, this key takes the real-hardware branch.
