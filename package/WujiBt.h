// SPDX-License-Identifier: BSD-2-Clause-Patent
// wuji Bluetooth (WCN7860 "peach" BT on QUPv3 wrapper 3 SE5 HS-UART): the official QcaBluetooth core (qbt_create, qbt_boot_variant
// at 3.2 Mbaud, 115200 as the fallback: Linux btqca.c version read, peripheral baud switch, rampatch and NVM download, HCI_Reset, BD
// address; HCI Read Local Version / Read BD_ADDR through qbt's host path) over a polled-FIFO board UART, with the SE5 clock from
// Sm8850Platform/Sm8850GeniUart.c, serving iOS's bluetoothd through QcaBluetooth's UART.SK transport (src/qbt_transport.c) as
// UniXNU-sheng BluetoothProbe.cpp does. Gated on wuji-f bit 0x80 (WUJI_F_BLUETOOTH); nothing runs while the bit is clear. Wi-Fi
// (wuji-f 0x2) may run too: both take the WCN supplies from WujiWcnPower.c. See WujiBt.cpp for the facts.
#ifndef WUJI_BT_H
#define WUJI_BT_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define WUJI_F_BLUETOOTH 0x80u

// [0] step (1 started .. 10 qbt_boot done, 11 HCI reads done; negative: the step that failed), [1] SE5 GENI_FW_REVISION_RO,
// [2] UART baud (host side), [3] QUP wrapper 3 hardware version, [4] bytes received, [5] qbt_boot result (0 or a negative errno;
// 1 = not run yet), [6] QCA SoC id, [7] QCA product id. For BootLog/diagnostic pages (weak import, as native_buttons_stats).
extern volatile int32_t wuji_bt_stats[8];

// From native_legacy_display_late_probe (LegacyDisplayProbe.cpp), before launchd: the BD address on /chosen and /arm-io/bluetooth,
// the bluetooth IOService, qbt_create and qbt_transport_init (kern.qbt_power_on then queues instead of EBUSY), the worker and
// process-watch threads. No hardware. Returns at once unless wuji-f has bit 0x80.
void wuji_bt_early(void);
// The feature thread's bluetooth step (after Wi-Fi's): lets the worker touch the hardware (it brings the controller up, reports the
// power result to the transport and serves bluetoothd). Runs wuji_bt_early first if the late probe did not.
void wuji_bt_start(void);

// ---- WujiBtCore.c: pure computations, host-testable ----

// GENI_SER_M_CLK_CFG CLK_DIV for baud from source_hz with the given oversampling (16 on QUP >= 2.5), as QcaBluetooth
// src/qbt_geni.c qbt_geni_set_rate: the nearest divider, rejected (-1) when it is 0 or above 4095 or the rate is more than 1% off.
int wuji_bt_clk_div(uint32_t source_hz, uint32_t baud, unsigned oversampling, uint32_t *div);

// geni_se_config_packing(se, 8, 4, false, ...) of Linux qcom-geni-se.c (qcom_geni_serial_port_setup): 8-bit words, four per FIFO
// word, least significant byte first (= qbt_geni.c's 0x4380e / 0xc3e0e).
void wuji_bt_geni_packing(uint32_t *cfg0, uint32_t *cfg1);

// UniXNU-sheng package/BluetoothProbe.cpp address(): FNV-1a 64 over "unixnu-bluetooth" then the /chosen unique-chip-id bytes;
// the first six bytes, locally administered unicast. -1 when the seed is empty or all zero.
int wuji_bt_address(const uint8_t *seed, size_t length, uint8_t address[6]);

// ---- QcaBtFirmware.c: Peach Bluetooth firmware from the Data volume ----

// qbt_platform.firmware_get for the names btqca.c asks for through qbt_boot_variant ("qca/brhbtfw20.tlv", "qca/brhbtnv20.bin",
// "qca/brhbtnv20.bNN"..): /private/var/ngpu/firmware/qca/<name without qca/> (sheng's BluetoothFirmware.c prefix). Returns 0 or a
// positive errno (ENOENT for a name outside the Peach pattern, EAGAIN before the Data addon is mounted).
int wuji_qcabt_firmware_read(const char *name, uint8_t **data, size_t *size);
void wuji_qcabt_firmware_release(uint8_t *data, size_t size);
// Waits up to seconds for the Data addon (native_gpu_addon_stage >= 1); 0 or EAGAIN.
int wuji_qcabt_firmware_wait(unsigned seconds);

#ifdef __cplusplus
}
#endif
#endif
