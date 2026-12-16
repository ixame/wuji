// SPDX-License-Identifier: BSD-2-Clause-Patent
// wuji Bluetooth: the pure parts of WujiBt.cpp (no registers), so a host build can check them. Each follows the source named at
// the function. The UART clock itself is UniXNU's Sm8550GeniUart.c sequence, ported for wrapper 3 SE5 in
// Sm8850Platform/Sm8850GeniUart.c; H4 framing, the EDL version reply and HCI_Reset are QcaBluetooth's (qbt_core.c, btqca.c).
#include "WujiBt.h"

int wuji_bt_clk_div(uint32_t source_hz, uint32_t baud, unsigned oversampling, uint32_t *div) {
    // qbt_geni_set_rate: div = round(hz / (baud * sample)), 1 <= div <= 4095, |hz / div - target| * 100 <= target.
    if (!div || !baud || !source_hz || (oversampling != 16 && oversampling != 32)) return -1;
    const uint64_t target = (uint64_t)baud * oversampling, d = ((uint64_t)source_hz + target / 2) / target;
    if (!d || d > 4095) return -1;
    const uint64_t actual = (uint64_t)source_hz / d, diff = actual > target ? actual - target : target - actual;
    if (diff * 100 > target) return -1;
    *div = (uint32_t)d;
    return 0;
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

int wuji_bt_address(const uint8_t *seed, size_t length, uint8_t address[6]) {
    static const char domain[] __attribute__((section("__DATA_CONST,__const"))) = "unixnu-bluetooth";
    uint64_t hash = 0xcbf29ce484222325ull;
    for (unsigned i = 0; i < sizeof(domain) - 1; i++) hash = (hash ^ (uint8_t)domain[i]) * 0x100000001b3ull;
    int nonzero = 0;
    for (size_t i = 0; seed && i < length; i++) {nonzero |= seed[i] != 0; hash = (hash ^ seed[i]) * 0x100000001b3ull;}
    if (!nonzero) return -1;
    for (unsigned i = 0; i < 6; i++) address[i] = (uint8_t)(hash >> (i * 8));
    address[0] = (uint8_t)((address[0] & 0xfe) | 2);
    return 0;
}
