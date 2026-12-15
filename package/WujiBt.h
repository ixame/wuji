// SPDX-License-Identifier: BSD-2-Clause-Patent
// wuji Bluetooth (WCN7860 "peach" BT on QUPv3 wrapper 3 SE5 HS-UART), milestone 1: UART up, QCA version request and HCI_Reset
// answered. Gated on wuji-f bit 0x80 (WUJI_F_BLUETOOTH); nothing runs while the bit is clear. See WujiBt.cpp for the facts.
#ifndef WUJI_BT_H
#define WUJI_BT_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define WUJI_F_BLUETOOTH 0x80u

// [0] step (1 started .. 10 HCI_Reset answered; negative: the step that failed), [1] SE5 GENI_FW_REVISION_RO, [2] DFS level << 16 |
// divider, [3] QUP wrapper 3 hardware version, [4] bytes received, [5] 0x100 | HCI_Reset status (0 = none), [6] QCA SoC id,
// [7] QCA product id. For BootLog/diagnostic pages (weak import, as native_buttons_stats).
extern volatile int32_t wuji_bt_stats[8];

// Started from native_legacy_display_late_probe (LegacyDisplayProbe.cpp), after wuji_battery_start(). Returns at once unless
// wuji-f has bit 0x80; the work runs on its own kernel thread.
void wuji_bt_start(void);

// ---- WujiBtCore.c: pure computations, host-testable ----

// One DFS perf level of an RCG in Hz, as Linux clk-rcg2.c clk_rcg2_dfs_populate_freq + calc_rate compute it from SE_PERF_DFSR(l)
// (perf), SE_PERF_M_DFSR(l) and SE_PERF_N_DFSR(l). Source select 0 = XO 19.2 MHz, 1 = GPLL0 600 MHz, 6 = GPLL0 even 300 MHz
// (the QUP SE parent map of gcc-sm8550.c / gcc-sm8650.c, gcc_parent_map_0); 0 for any other source.
uint64_t wuji_bt_dfs_hz(uint32_t perf, uint32_t m_reg, uint32_t n_reg);

// The level and serial clock divider (GENI_SER_M_CLK_CFG CLK_DIV) for baud with the given oversampling (16 on QUP >= 2.5), as
// qcom_geni_serial.c get_clk_div_rate: an exact divider first, else the smallest error within tolerance_ppm. Returns the level
// index or -1. hz[i] == 0 marks an unusable level.
int wuji_bt_pick_clock(const uint64_t *hz, unsigned count, uint32_t baud, unsigned oversampling, uint32_t tolerance_ppm,
                       uint32_t *div, uint32_t *error_ppm);

// geni_se_config_packing(se, 8, 4, false, ...) of Linux qcom-geni-se.c (qcom_geni_serial_port_setup): 8-bit words, four per FIFO
// word, least significant byte first.
void wuji_bt_geni_packing(uint32_t *cfg0, uint32_t *cfg1);

// The first complete H4 event (0x04, code, length, parameters) in b[0..n): returns its total length and sets *start to its offset
// (bytes before it are noise), or 0 if none is complete yet.
size_t wuji_bt_h4_event(const uint8_t *b, size_t n, size_t *start);

// A Command Complete event (0x0e) for opcode: returns the first return parameter (the status) and points *ret at the return
// parameters; -1 if the event is something else.
int wuji_bt_cmd_complete(const uint8_t *event, size_t length, uint16_t opcode, const uint8_t **ret, size_t *ret_length);

// QCA EDL version reply (btqca.c qca_read_soc_version, WCN3991 and later: Command Complete of 0xfc00 whose return parameters are
// cresp 0x00, rtype 0x19, one byte, then struct qca_btsoc_version). 0 and the fields, or -1.
struct wuji_bt_qca_version {uint32_t product_id, soc_id; uint16_t patch_ver, rom_ver;};
int wuji_bt_qca_version(const uint8_t *ret, size_t ret_length, struct wuji_bt_qca_version *version);

#ifdef __cplusplus
}
#endif
#endif
