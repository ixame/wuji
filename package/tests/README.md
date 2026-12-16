# Wuji offline tests

Run from the device repository on an Apple silicon Mac with Python 3.11+, Clang and mtools.

```sh
python3.12 -B package/tests/run.py
```

The standalone run omits external component suites. For the full run use the prepared local sources from the 24A446 build. The paths below assume sibling UniXNU and refs directories.

```sh
python3.12 -B package/tests/run.py \
    --ufs ../UniXNU/out/feeds/ShengUfs-9dc8c54d \
    --wifi ../UniXNU/out/feeds/Ath12kWifi-6f8a612d \
    --bt ../refs/QcaBluetooth
```

The runner checks UFS and Wi-Fi HEAD against unixnu.lock and Bluetooth against the local override in porting.toml. It needs the sibling UniXNU/kits/VerifiedRoot, OpenSSL 3 (set OPENSSL_PREFIX for a different prefix), Ath12kWifi out/pinned and out/wpa-src, and QcaBluetooth out/linux. The Wi-Fi and Bluetooth component fixtures run with ASan and UBSan. Missing mtools skips the FAT32 test. A complete run has no skips. Binaries and synthetic files live in temporary directories. The runner neither downloads dependencies nor invokes device commands.

## Coverage by porting area

The comparison follows [ios-hyper workbench](https://github.com/melvincarroz/ios-hyper/tree/f43bf47/workbench) at f43bf47. Each row identifies the behavior under test. Coverage is partial within each area. Hardware drivers, boot loaders and host tools differ across the projects.

| Area | Offline checks | Entry points |
| --- | --- | --- |
| configuration | Boot argument uniqueness, size budget, profile flags and patch ordering inputs | test_board |
| firmware | Missing RAM16 define, memory window and BDS timeout | test_board |
| cpu | SMP options and independent frequency ceilings on two clusters | test_board, test_drivers |
| memory | DT window, loader margin, fragmented ranges, reservations and rejection of inconsistent boot metadata | test_board |
| storage | Extent slicing, root windows, transfer completion, SMMU handoff, root publication and verified table cache | test_tools, --ufs |
| display | Flip eligibility, fallback on missing or failed fence, DSI busy and timeout, brightness, frame statistics | test_drivers, wuji_frame_stats, test_tools |
| input | Contact debounce, tracking, release, power and volume buttons, PMIC read failure | wuji_peripherals, test_drivers |
| gpu | Production governor decisions, frequency table, mode flags, synthetic FAT32 conversion | wuji-native-test.py, test_board, test_tools |
| network | Apple80211 scan results, cache and queue policy, export, control and event handling | wifi_*_host, test_tools, --wifi |
| bluetooth | UART divisor and packing, address generation, GENI, coexistence and runtime | wuji_peripherals, --bt |
| appsync | Default disabled in both settings, preserved during GPU mode changes | test_board, test_tools |
| cellular | No implemented Wuji modem stack to exercise | pending |
| audio | AudioReach playback framing, short buffers, I2C, SMEM and two GLINK endpoints | wuji_peripherals, geni_i2c_host, ipc_host |
| sensors | Orientation filtering, SUID and stream requests | wuji_peripherals |
| power | Battery protocol, thermal levels, boot power policy and reboot register model | battmgr_host, wuji_thermallevel_host, boot_power_host, boot_reset_host |
| packaging | Prelink roots and fileset records, launchd labels, addon headers and size checks | test_board, test_tools |
| diagnostics | DWC3 queue wraparound, latency ring, log replay, Wi-Fi reporting and boot clocks | usb_host, wuji_peripherals, test_tools |

The C/C++ tests use production sources or extract the relevant functions into host fixtures. The direct flip test stops at submission. It cannot confirm panel latch timing. A mock RAM map cannot qualify a 12 GB tablet. Boot arguments alone cannot validate SpringBoard stability, app launches or installation. RF association, real GPU and CPU clocks, standby, actual speaker output, end-to-end boot and sustained frame pacing still need hardware validation. Hyper-specific loaders, QEMU targets, camera, cellular, other boards' touch controllers and account services have no equivalent test here.

## Provenance

The four Wi-Fi host fixtures, boot power, boot reset, GENI I2C and battery manager fixtures come from UniXNU-sheng package/tests at 639d6a0. See LICENSE.sheng and individual SPDX headers. The reset fixture uses preloaded register responses to exercise the production transaction without a scheduling race. Optional component tests remain in their original checkouts.
