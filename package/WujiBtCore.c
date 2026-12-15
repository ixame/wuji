// SPDX-License-Identifier: BSD-2-Clause-Patent
// wuji Bluetooth: the pure parts of WujiBt.cpp (no registers), so a host build can check them. Each follows the Linux source named
// at the function; the UART clock table they stand in for is UniXNU-sm8550-common kits/Sm8550Platform/Sm8550GeniUart.c:11-17
// (115200 = 7.3728 MHz, 3.2 Mbaud = 51.2 MHz, both GPLL0 even with M/N, oversampling 16), which wuji cannot reuse directly because
// it writes the SM8550 UART14 RCG (0x1e760): wuji only reads its SE5 RCG (0xa8640, WujiBt.cpp kSe5Rcg) and selects one of its DFS
// levels through the SE's own SE_GENI_CLK_SEL (Linux spi-geni-qcom.c setup_fifo_params does the same).
#include "WujiBt.h"

#define WUJI_BT_XO_HZ 19200000ull

uint64_t wuji_bt_dfs_hz(uint32_t perf, uint32_t m_reg, uint32_t n_reg) {
    // clk_rcg2_dfs_populate_freq: hid_width 5, CFG_SRC_SEL_MASK 0x700, CFG_MODE_MASK 0x3000, mnd_width 16.
    uint64_t rate;
    switch ((perf >> 8) & 7u) {
    case 0: rate = WUJI_BT_XO_HZ; break;
    case 1: rate = 600000000ull; break;
    case 6: rate = 300000000ull; break;
    default: return 0;
    }
    const uint32_t pre_div = perf & 0x1fu, mode = (perf >> 12) & 3u;
    // calc_rate: rate * 2 / (hid_div + 1), then rate * m / n with mode.
    if (pre_div) rate = rate * 2 / (pre_div + 1);
    if (mode) {
        const uint32_t m = m_reg & 0xffffu, n = ((~n_reg) & 0xffffu) + m;
        if (!m || !n || m >= n) return 0;
        rate = rate * m / n;
    }
    return rate;
}

int wuji_bt_pick_clock(const uint64_t *hz, unsigned count, uint32_t baud, unsigned oversampling, uint32_t tolerance_ppm,
                       uint32_t *div, uint32_t *error_ppm) {
    if (!hz || !div || !error_ppm || !baud || !oversampling) return -1;
    const uint64_t want = (uint64_t)baud * oversampling;
    int best = -1;
    uint64_t bestErr = ~0ull, bestHz = 0;
    uint32_t bestDiv = 0;
    for (unsigned i = 0; i < count; i++) {
        if (hz[i] < want) continue;
        uint64_t d = (hz[i] + want / 2) / want;
        if (!d || d > 0xfffu) continue;                 // GENI_SER_M_CLK_CFG CLK_DIV_MSK GENMASK(15, 4)
        const uint64_t actual = hz[i] / (d * oversampling);
        const uint64_t delta = actual > baud ? actual - baud : baud - actual;
        const uint64_t err = delta * 1000000ull / baud;
        // get_clk_div_rate prefers an exact multiple at the lowest rate; otherwise the closest rate.
        if (err < bestErr || (err == bestErr && hz[i] < bestHz)) {best = (int)i; bestErr = err; bestHz = hz[i]; bestDiv = (uint32_t)d;}
    }
    if (best < 0 || bestErr > tolerance_ppm) return -1;
    *div = bestDiv;
    *error_ppm = (uint32_t)bestErr;
    return best;
}

void wuji_bt_geni_packing(uint32_t *cfg0, uint32_t *cfg1) {
    // geni_se_config_packing(bpw 8, pack_words 4, msb_to_lsb false): idx_start 0, PACKING_START_SHIFT 5, PACKING_DIR_SHIFT 4,
    // PACKING_LEN_SHIFT 1, PACKING_STOP_BIT on the last vector, PACKING_VECTOR_SHIFT 10.
    uint32_t cfg[4];
    for (unsigned i = 0; i < 4; i++) cfg[i] = ((8u * i) << 5) | (7u << 1);
    cfg[3] |= 1u;
    *cfg0 = cfg[0] | (cfg[1] << 10);
    *cfg1 = cfg[2] | (cfg[3] << 10);
}

size_t wuji_bt_h4_event(const uint8_t *b, size_t n, size_t *start) {
    for (size_t s = 0; s < n; s++) {
        if (b[s] != 0x04) continue;
        if (s + 3 > n) return 0;
        const size_t total = 3u + b[s + 2];
        if (s + total > n) return 0;
        *start = s;
        return total;
    }
    return 0;
}

int wuji_bt_cmd_complete(const uint8_t *event, size_t length, uint16_t opcode, const uint8_t **ret, size_t *ret_length) {
    // HCI Command Complete: 0x04 0x0e plen, Num_HCI_Command_Packets, Command_Opcode (little endian), return parameters.
    if (length < 7 || event[0] != 0x04 || event[1] != 0x0e || (size_t)event[2] + 3 != length) return -1;
    if ((uint16_t)(event[4] | event[5] << 8) != opcode) return -1;
    if (ret) *ret = event + 6;
    if (ret_length) *ret_length = length - 6;
    return event[6];
}

static uint32_t le32(const uint8_t *p) {return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;}

int wuji_bt_qca_version(const uint8_t *ret, size_t ret_length, struct wuji_bt_qca_version *version) {
    // btqca.c: EDL_CMD_REQ_RES_EVT 0x00, EDL_PATCH_VER_REQ_CMD 0x19, rlen = sizeof(edl_event_hdr) + sizeof(version) + 1 = 15, the
    // version at edl->data + 1: __le32 product_id, __le16 patch_ver, __le16 rom_ver, __le32 soc_id.
    if (!ret || !version || ret_length < 15 || ret[0] != 0x00 || ret[1] != 0x19) return -1;
    const uint8_t *v = ret + 3;
    version->product_id = le32(v);
    version->patch_ver = (uint16_t)(v[4] | v[5] << 8);
    version->rom_ver = (uint16_t)(v[6] | v[7] << 8);
    version->soc_id = le32(v + 8);
    return 0;
}
