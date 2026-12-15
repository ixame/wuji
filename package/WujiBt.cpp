// SPDX-License-Identifier: BSD-2-Clause-Patent
// wuji Bluetooth, milestone 1 (wuji-f bit 0x80): the controller's UART up, the QCA version request and HCI_Reset answered. Nothing
// here runs while the bit is clear. One kernel thread, polled FIFO mode, no interrupts, no DMA, no SMMU.
//
// Hardware, from wuji's Android devicetree (captures/wuji-gpu/wuji.dts):
// - Controller: the WCN7860 "peach" combo chip (bt_peach, compatible qcom,peach-bt; Wi-Fi is the same chip on PCIe, cnss-peach,
//   supported-ids 0x110e). Its BT side is on the HS-UART alias hsuart0 = qupv3_se18_4uart, qcom,msm-geni-serial-hs at 0x01994000
//   (QUPv3 wrapper 3 at 0x019c0000, SE5; GCC clock 0x7c = GCC_QUPV3_WRAP3_S5_CLK by the 0x72 + 2n pattern from SE13's 0x72),
//   GIC SPI 0x24b, wake byte 0xfd on TLMM 27 (IBS). Pins: CTS 24, RTS 25, TX 26, RX 27, function qup3_se5_l0..l3 when active,
//   "gpio" in the default state (pulls: CTS none, RTS down, TX up, RX down; active RX none).
// - Enable: qcom,bt-reset-gpio = PMH0104 (SPMI SID 9) GPIO 5 (pinctrl@8800, bt_uwb_en: function normal, power-source 1,
//   bias-disable, output). Not a TLMM pin, unlike sheng's GPIO 81. PMH0104 sits on SPMI BUS 1 (wuji.dts spmi1_bus spmi@c437000,
//   chnl_owner 0x0c43b000), which ButtonProbe.cpp's wuji_spmi_read8/write8 cannot reach (they search bus 0's APIDs and owner table
//   only, so they would return -2): this file carries its own bus-aware copy of data-a-live's v8 arbiter access (spmiSetup below),
//   and writes the pin in the register order TouchProbe.cpp uses for the touch avdd switch (PMH0110 GPIO 8).
//   qcom,bt-sw-ctrl-gpio = TLMM 18 (read only).
// - Supplies (bt_peach *-supply, voted on through the apps RSC as TouchProbe.cpp's rpmhVote votes L4B_E0): S2J_E1 (aon, dig,
//   rfa0p75), S1J_E1 (bt-vdd-wlan-aon), S7F_E0 (rfa1p25), S8F_E0 (rfa1p8), L6K_E1 (ant-ldo), L3G_E0 (vdd12-io), L2G_E0
//   (vdd18-aon); minimum voltages from the *-config properties. Clock: rpmhcc 6 = RPMH_RF_CLK1 ("bt_rf_clk1"), cmd-db rfclka1.
//
// Reused code and where it comes from (the user's rule: reuse, don't rewrite):
// - Sequence and staging: UniXNU-sheng package/BluetoothProbe.cpp powerOn() (:353-399): UART pins as GPIOs with their pulls,
//   enable low, enable high, then the UART function; RTS forced ready (:220 uwr(0x2ac, 0x80000001)); the internal loopback check
//   before the controller is used (:331-350 loopbackCheck, SE_UART_LOOPBACK_CFG 0x22c = 3); version range check of the wrapper
//   (:375 wrapper.va[1] >= 0x20050000) and protocol check (:376 ((fw >> 8) & 255) == 2).
// - Register windows, first-access logging, TLMM pin writes: wuji package/TouchProbe.cpp mapWindow/rd/wr/next/gpio (:52-79, :182).
// - RPMh votes: TouchProbe.cpp :388-463 (rhLookup, rhSync, rpmhVote), parameterised by resource and commands.
// - PMIC GPIO writes: TouchProbe.cpp :748-760 (avdd). SPMI v8 on bus 1: data-a-live xnu/patches/0255-therm-gpio.patch ps_apid
//   (:42-89: bus 1's APIDs numbered after bus 0's, FEATURES +4/+8, one APID->PPID map, an owner table per bus indexed from the
//   bus's first APID), 0247-therm-read.patch pandora_spmi_read (:69-87, observer 0x0c4c0000 + 0x20 * APID) and
//   0252-therm-tm-setup.patch pandora_spmi_write (:117-175, chnls 0x0c900000 + 0x200 * APID).
// - QUP wrapper 3 clocks: UniXNU-data-a-live wsl/pandora_amp.c :21, :57-58, :158-188 (vote 0x52018 bits 8-12, branches 0x233f0,
//   0x233f4, 0x233f8, 0x2340c, SE0 RCG 0xa8014). SE5's vote bit, branch and RCG: wuji's UEFI ClockDxe.efi (see kSe5Rcg).
// - GENI UART programming: Linux drivers/tty/serial/qcom_geni_serial.c (qcom_geni_serial_port_setup, set_termios, start_rx,
//   stop_rx, handle_rx) and drivers/soc/qcom/qcom-geni-se.c (geni_se_init, geni_se_io_init, geni_se_irq_clear,
//   geni_se_select_fifo_mode), as UniXNU-data-a-live wsl/pandora_amp.c does the I2C protocol on the same wrapper in FIFO mode.
// - HCI: Linux drivers/bluetooth/btqca.c qca_read_soc_version (EDL 0xfc00 / 0x19) and hci_qca.c (115200 at start-up).
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include "WujiLog.h"
#include "WujiBt.h"

extern "C" {
volatile int32_t wuji_bt_stats[8];
}

namespace {
constexpr uint64_t kGcc = 0x00100000, kGccSize = 0xb0000, kSe = 0x01994000, kQup = 0x019c0000, kTlmm = 0x0f100000;
constexpr uint64_t kRsc = 0x18920000, kCmdDb = 0x81c60000;
constexpr uint32_t kCmdDbSize = 0x20000;
// GCC (gcc-kaanapali.c through pandora_amp.c): wrapper 3 core2x/core/m_ahb/s_ahb then SE0 are bits 8-12 of 0x52018. Wrapper 1
// in 0x52008 has its four wrapper clocks at 18-21 and SE5 at 27 (pandora_amp.c :100), wrapper 4 in 0x52018 its four at 22-25 and
// SE0 at 26 (TouchProbe.cpp kGccVoteBits): SE n = first wrapper bit + 4 + n, so wrapper 3 SE5 = 17, which ClockDxe confirms (below);
// apfs-107 read the vote word 0x7c00000 -> 0x7c21f00.
constexpr uint32_t kGccVote = 0x52018, kWrap3Bits = 0x1fu << 8, kSe5VoteBit = 1u << 17;
const uint32_t kWrap3Branches[4] __attribute__((section("__DATA_CONST,__const"))) = {0x233f0, 0x233f4, 0x233f8, 0x2340c};
// SE5's branch and RCG, from wuji's own UEFI clock driver (uefi-wuji/Binaries/wuji/QcomPkg/Drivers/ClockDxe/ClockDxe.efi, the
// clock and domain tables): gcc_qupv3_wrap3_s5_clk CBCR 0x98630, BCR 0x98000, vote 0x42018 bit 17, its domain's CMD_RCGR 0x98640
// with a 19-entry frequency table (7.3728 MHz first; wrapper 3 SE0's domain has a 14-entry one, the same first 14 rates), so SE5's
// DFS levels need not be SE0's. ClockDxe's GCC offsets are the HLOS ones minus 0x10000: its wrap3 s0 RCG 0x98014, wrap4 s0 RCG
// 0x99014, wrap1 s5 CBCR/RCG 0x8508/0x8518 and vote 0x42018 are pandora_amp.c's 0xa8014, TouchProbe.cpp's 0xa9014 (read on wuji),
// gcc-kaanapali.c's 0x18508/0x18518 (data-a-live PLAN.md) and 0x52018. Wrapper 3's SE RCGs are 0xa8014 0xa8150 0xa828c 0xa83c8
// 0xa8504 0xa8640; its last registers are the IBI branches 0xa876c-0xa8778 and the ibi_ctrl RCG 0xa877c: ClockDxe has no register
// in 0xa8780-0xa8fff. apfs-107 scanned 0xa8000-0xa9000 word by word for RCG look-alikes and the thread never returned (other CPUs
// ran on): no scan any more, only SE5's own registers.
constexpr uint32_t kSe5Cbcr = 0xa8630, kSe5Rcg = 0xa8640;
constexpr uint32_t kBtEnPpid = 0x98c;   // PMH0104 (SID 9) GPIO 5: pinctrl@8800 holds GPIO 1 at 0x88; on SPMI bus 1
// SPMI arbiter v8 (ButtonProbe.cpp header; pandora 0128/0252/0255): core (FEATURES +4 bus 0 APIDs, +8 bus 1 APIDs, 13 bits), the
// shared APID->PPID map, bus 1's owner table, EE 0's observer channels, the read-write channels.
constexpr uint64_t kSpmiCore = 0x0c400000, kSpmiMap = 0x0c403000, kSpmiOwn1 = 0x0c43b000, kSpmiObs = 0x0c4c0000,
                   kSpmiChnls = 0x0c900000;
constexpr uint32_t kSpmiMaxApids = 8192;
constexpr unsigned kSwCtrl = 18, kCts = 24, kRts = 25, kTx = 26, kRx = 27;
// TLMM function number of qup3_se5_l0..l3 on GPIO 24-27: NOT KNOWN (pinctrl-kaanapali.ko not read yet). QUP functions are 1 on
// every wuji/pandora pin verified so far (touch GPIO 48-51 qup4_se0, amp GPIO 64-65 qup3_se0), so 1; the log shows each CTL word.
constexpr unsigned kUartFunc = 1;
constexpr uint32_t kInitBaud = 115200;
constexpr unsigned kStartDelayS = 60;   // after the touch thread's RPMh vote (it starts 20 s in)

// GENI SE registers (include/linux/soc/qcom/geni-se.h, qcom_geni_serial.c).
enum : uint32_t {
    FORCE_DEFAULT = 0x20, OUTPUT_CTRL = 0x24, CGC_CTRL = 0x28, GENI_STATUS = 0x40, M_CLK_CFG = 0x48, S_CLK_CFG = 0x4c,
    IF_DISABLE = 0x64, FW_REVISION = 0x68, CLK_SEL = 0x7c, LOOPBACK_CFG = 0x22c, IO_MACRO_CTRL = 0x240, BYTE_GRAN = 0x254,
    DMA_MODE_EN = 0x258, TX_TRANS_CFG = 0x25c, TX_PACKING0 = 0x260, TX_PACKING1 = 0x264, TX_WORD_LEN = 0x268,
    TX_STOP_BIT_LEN = 0x26c, TX_TRANS_LEN = 0x270, RX_TRANS_CFG = 0x280, RX_PACKING0 = 0x284, RX_PACKING1 = 0x288,
    RX_WORD_LEN = 0x28c, RX_STALE_CNT = 0x294, TX_PARITY_CFG = 0x2a4, RX_PARITY_CFG = 0x2a8, MANUAL_RFR = 0x2ac,
    M_CMD0 = 0x600, M_CMD_CTRL = 0x604, M_IRQ_STATUS = 0x610, M_IRQ_EN = 0x614, M_IRQ_CLEAR = 0x618,
    S_CMD0 = 0x630, S_CMD_CTRL = 0x634, S_IRQ_STATUS = 0x640, S_IRQ_EN = 0x644, S_IRQ_CLEAR = 0x648,
    TX_FIFO = 0x700, RX_FIFO = 0x780, TX_FIFO_STATUS = 0x800, RX_FIFO_STATUS = 0x804, TX_WATERMARK = 0x80c,
    RX_WATERMARK = 0x810, RX_RFR_WATERMARK = 0x814, GENI_IOS = 0x908, DMA_TX_IRQ_CLR = 0xc44, DMA_RX_IRQ_CLR = 0xd44,
    GSI_EVENT_EN = 0xe18, SE_IRQ_EN = 0xe1c, HW_PARAM_0 = 0xe24, HW_PARAM_1 = 0xe28, DMA_GENERAL_CFG = 0xe30,
};
constexpr uint32_t M_CMD_DONE = 1u << 0, M_CMD_CANCEL = 1u << 4, M_CMD_ABORT = 1u << 5, S_CMD_CANCEL = 1u << 4,
                   S_CMD_ABORT = 1u << 5, M_ACTIVE = 1u << 0, S_ACTIVE = 1u << 12;
// M_COMMON_GENI_M_IRQ_EN / S_COMMON_GENI_S_IRQ_EN (geni-se.h), plus the bits the UART driver polls.
constexpr uint32_t kMIrqEn = (0x3fu << 1) | (1u << 22) | (1u << 23) | (1u << 24) | (1u << 25) | (1u << 28) | (1u << 29) | M_CMD_DONE;
constexpr uint32_t kSIrqEn = (0x1fu << 1) | (0x1fu << 9) | (1u << 24) | (1u << 25) | (1u << 26) | (1u << 27);
constexpr uint32_t kSRxErrors = (0xfu << 9) | (1u << 25);   // S_GP_IRQ_0..3 (parity, break) and RX FIFO overflow

struct Window {IOMemoryMap *map; volatile uint32_t *va;};
struct Bt {
    Window gcc, se, qup, rsc, db, pin[5];   // pin: 18, 24, 25, 26, 27
    Window spmiCore, spmiMap, spmiOwn, spmiObs, spmiChnl;   // spmiObs/spmiChnl: the page holding BT_EN's channel
    uint32_t spmiObsOff, spmiChnlOff;       // the channel's offset in that page (spmiChnl unmapped unless EE 0 owns BT_EN)
    uint32_t level, div, rxDepth, rxTotal, sErrors;
    uint8_t rx[256];
    unsigned rxLength;
};
Bt *gBt;
uint32_t gStarted;

bool mapWindow(Window &w, uint64_t base, uint64_t size) {
    IODeviceMemory *memory = IODeviceMemory::withRange(base, size);
    w.map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    w.va = w.map ? reinterpret_cast<volatile uint32_t *>(w.map->getVirtualAddress()) : nullptr;
    return w.va != nullptr;
}
uint32_t rd(const Window &w, uint32_t off) {
    uint32_t v = w.va[off / 4];
    __asm__ volatile("dmb oshld" ::: "memory");
    return v;
}
void wr(const Window &w, uint32_t off, uint32_t v) {
    __asm__ volatile("dmb oshst" ::: "memory");
    w.va[off / 4] = v;
    __asm__ volatile("dsb osh" ::: "memory");
}
uint32_t se(uint32_t off) {return rd(gBt->se, off);}
void seW(uint32_t off, uint32_t v) {wr(gBt->se, off, v);}
// Before the first access to each region, as TouchProbe.cpp next(): a bus hang leaves the name as the last line.
// 1.2 s, so the line reaches the USB console before a hang (apfs-107's live log dropped lines written 50 ms apart).
#define NEXT(what, pa) do {WUJI_LOG("wuji bt: next: first access to " what " at %#llx\n", (unsigned long long)(pa)); IOSleep(1200);} \
    while (0)
int fail(int step) {wuji_bt_stats[0] = -step; WUJI_LOG("wuji bt: step %d failed\n", step); return -step;}
uint64_t nowUs() {uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000;}

// TLMM CTL: pull [1:0] (1 down, 3 up), func [5:2], drive [8:6] = mA/2-1, OE [9], EGPIO_PRESENT [11], EGPIO_ENABLE [12]
// (TouchProbe.cpp gpio(), pandora pt_gpio).
void gpio(Window &w, unsigned func, unsigned pull, unsigned ma, int out) {
    if (out >= 0) wr(w, 4, out ? 2u : 0u);
    uint32_t ctl = rd(w, 0) & ~0x3ffu;
    ctl |= pull | (func << 2) | ((ma / 2 - 1) << 6) | (out >= 0 ? 0x200u : 0u);
    if (ctl & (1u << 11)) ctl |= 1u << 12;
    wr(w, 0, ctl);
}
// Stage: 0 before anything, 1 after BT_EN high (GPIO 18 = SW_CTRL), 2 with the UART function.
const unsigned kPins[5] __attribute__((section("__DATA_CONST,__const"))) = {kSwCtrl, kCts, kRts, kTx, kRx};
void pinsDump(unsigned stage) {
    const unsigned *pins = kPins;
    WUJI_LOG("wuji bt: pins[%u]: %u=%#x/%u %u=%#x/%u %u=%#x/%u %u=%#x/%u %u=%#x/%u\n", stage,
             pins[0], rd(gBt->pin[0], 0), rd(gBt->pin[0], 4) & 3u, pins[1], rd(gBt->pin[1], 0), rd(gBt->pin[1], 4) & 3u,
             pins[2], rd(gBt->pin[2], 0), rd(gBt->pin[2], 4) & 3u, pins[3], rd(gBt->pin[3], 0), rd(gBt->pin[3], 4) & 3u,
             pins[4], rd(gBt->pin[4], 0), rd(gBt->pin[4], 4) & 3u);
}

// ---- clocks: wrapper 3 votes (pandora_amp.c pa_clocks), SE5's branch and RCG (kSe5Cbcr, kSe5Rcg) ----

bool branchOn(uint32_t cbcr) {return !(rd(gBt->gcc, cbcr) & 0x80000000u);}
// SE5's branch after the vote (CLK_OFF, bit 31): the first access to GCC page 0x1a8000, on its own so a hang there is named.
int se5Branch() {
    for (unsigned t = 0; t < 10000 && !branchOn(kSe5Cbcr); t++) IODelay(1);
    const uint32_t cbcr = rd(gBt->gcc, kSe5Cbcr);
    WUJI_LOG("wuji bt: SE5 branch %#x = %#x\n", kSe5Cbcr, cbcr);
    return (cbcr & 0x80000000u) ? -1 : 0;
}
// SE5's RCG rates and the level and divider for baud (WujiBtCore.c). DFS on (SE_CMD_DFSR +0x14 bit 0): the eight perf levels, chosen
// through SE_GENI_CLK_SEL (Linux clk_rcg2_dfs_populate_freq, SE_PERF_DFSR +0x1c, M +0x5c, N +0x9c). DFS off: the RCG's current CFG
// (+4, the same fields), M (+8) and NOT(N-M) (+0xc) as level 0. Reads stop at 0xa86f8, inside SE5's RCG.
int pickClock(uint32_t baud) {
    const Window &g = gBt->gcc;
    const uint32_t rcg = kSe5Rcg, dfs = rd(g, rcg + 0x14);
    uint64_t hz[8] = {};
    WUJI_LOG("wuji bt: SE5 RCG %#x: cmd=%#x cfg=%#x m=%#x n=%#x dfs=%#x\n", rcg, rd(g, rcg), rd(g, rcg + 4), rd(g, rcg + 8),
             rd(g, rcg + 0xc), dfs);
    if (!(dfs & 1u)) {
        hz[0] = wuji_bt_dfs_hz(rd(g, rcg + 4), rd(g, rcg + 8), rd(g, rcg + 0xc));
        WUJI_LOG("wuji bt: SE5 RCG not in DFS mode: %llu Hz\n", (unsigned long long)hz[0]);
    } else for (unsigned l = 0; l < 8; l++) {
        const uint32_t perf = rd(g, rcg + 0x1c + 4 * l), m = rd(g, rcg + 0x5c + 4 * l), n = rd(g, rcg + 0x9c + 4 * l);
        hz[l] = wuji_bt_dfs_hz(perf, m, n);
        WUJI_LOG("wuji bt: rcg %#x level %u perf=%#x m=%#x n=%#x -> %llu Hz\n", rcg, l, perf, m, n, (unsigned long long)hz[l]);
    }
    const unsigned os = rd(gBt->qup, 4) >= 0x20050000u ? 16 : 32;   // qcom_geni_serial.c QUP_SE_VERSION_2_5; sheng :375
    uint32_t div = 0, ppm = 0;
    int level = wuji_bt_pick_clock(hz, 8, baud, os, 20000, &div, &ppm);
    if (level < 0) {WUJI_LOG("wuji bt: no DFS level gives %u baud x%u within 2%%\n", baud, os); return -1;}
    WUJI_LOG("wuji bt: %u baud: level %d (%llu Hz) div %u oversampling %u error %u ppm\n", baud, level,
             (unsigned long long)hz[level], div, os, ppm);
    gBt->level = (uint32_t)level; gBt->div = div;
    wuji_bt_stats[2] = (int32_t)(((uint32_t)level << 16) | div);
    return 0;
}
int clocks() {
    const Window &g = gBt->gcc;
    const uint32_t before = rd(g, kGccVote);
    wr(g, kGccVote, before | kWrap3Bits | kSe5VoteBit);
    for (uint32_t b : kWrap3Branches) {
        for (unsigned t = 0; t < 10000 && !branchOn(b); t++) IODelay(1);
        if (!branchOn(b)) {WUJI_LOG("wuji bt: wrapper 3 branch %#x off (%#x)\n", b, rd(g, b)); return -1;}
    }
    IODelay(100);   // SE5's own branch (kSe5Cbcr) is polled by se5Branch, after its own next: line
    WUJI_LOG("wuji bt: gcc vote %#x -> %#x\n", before, rd(g, kGccVote));
    return 0;
}

// ---- GENI UART, FIFO mode (qcom_geni_serial.c, qcom-geni-se.c) ----

// Stage: 0 as found, 1 set up, 2 after the controller commands.
void seDump(unsigned stage) {
    WUJI_LOG("wuji bt: se[%u]: fw=%#x if_disable=%#x status=%#x hw0=%#x hw1=%#x clk_sel=%#x m_clk=%#x dma=%#x m_irq=%#x "
             "s_irq=%#x tx=%#x rx=%#x ios=%#x io_macro=%#x loop=%#x rfr=%#x\n", stage, se(FW_REVISION), se(IF_DISABLE),
             se(GENI_STATUS), se(HW_PARAM_0), se(HW_PARAM_1), se(CLK_SEL), se(M_CLK_CFG), se(DMA_MODE_EN), se(M_IRQ_STATUS),
             se(S_IRQ_STATUS), se(TX_FIFO_STATUS), se(RX_FIFO_STATUS), se(GENI_IOS), se(IO_MACRO_CTRL), se(LOOPBACK_CFG),
             se(MANUAL_RFR));
}
bool waitClear(uint32_t reg, uint32_t mask, unsigned us) {
    for (unsigned i = 0; i < us; i++) {if (!(se(reg) & mask)) return true; IODelay(1);}
    return !(se(reg) & mask);
}
bool waitSet(uint32_t reg, uint32_t mask, unsigned us) {
    for (unsigned i = 0; i < us; i++) {if (se(reg) & mask) return true; IODelay(1);}
    return (se(reg) & mask) != 0;
}
// sheng stopEngine (:300-315) without the DMA resets: cancel, then abort, whatever command either sequencer still runs.
int stopEngine() {
    seW(SE_IRQ_EN, 0);
    if (se(GENI_STATUS) & M_ACTIVE) {
        seW(M_CMD_CTRL, 1u << 2);   // M_GENI_CMD_CANCEL
        if (!waitSet(M_IRQ_STATUS, M_CMD_CANCEL, 2000)) {seW(M_CMD_CTRL, 1u << 1); (void)waitSet(M_IRQ_STATUS, M_CMD_ABORT, 2000);}
    }
    if (se(GENI_STATUS) & S_ACTIVE) {
        seW(S_CMD_CTRL, 1u << 2);   // S_GENI_CMD_CANCEL
        if (!waitSet(S_IRQ_STATUS, S_CMD_CANCEL, 2000)) {seW(S_CMD_CTRL, 1u << 1); (void)waitSet(S_IRQ_STATUS, S_CMD_ABORT, 2000);}
    }
    for (unsigned i = 0; i < 64 && (se(RX_FIFO_STATUS) & 0x1ffffffu); i++) (void)se(RX_FIFO);
    seW(M_IRQ_CLEAR, ~0u); seW(S_IRQ_CLEAR, ~0u); seW(DMA_TX_IRQ_CLR, ~0u); seW(DMA_RX_IRQ_CLR, ~0u);
    return (se(GENI_STATUS) & (M_ACTIVE | S_ACTIVE)) ? -1 : 0;
}
// qcom_geni_serial_port_setup + geni_se_init + geni_se_select_fifo_mode + qcom_geni_serial_set_termios (8N1, no CTS flow, RTS
// forced ready as sheng :220). SE_IRQ_EN stays 0: nothing is attached to SPI 0x24b, the status registers are polled.
int seSetup() {
    if (stopEngine()) {WUJI_LOG("wuji bt: SE5 sequencers did not stop (status %#x)\n", se(GENI_STATUS)); return -1;}
    // geni_se_irq_clear (without arming SE_IRQ_EN) and geni_se_io_init.
    seW(GSI_EVENT_EN, 0);
    seW(CGC_CTRL, se(CGC_CTRL) | 0x7fu);                     // DEFAULT_CGC_EN
    seW(DMA_GENERAL_CFG, se(DMA_GENERAL_CFG) | 0xfu);        // AHB_SEC_SLV_CLK_CGC_ON | DMA_AHB_SLV_CFG_ON | DMA_TX/RX_CLK_CGC_ON
    seW(OUTPUT_CTRL, 0x7fu);                                  // DEFAULT_IO_OUTPUT_CTRL_MSK
    seW(FORCE_DEFAULT, 1u);
    seW(DMA_MODE_EN, se(DMA_MODE_EN) & ~1u);                  // FIFO mode
    // geni_se_config_packing(8, 4, lsb first) and BYTE_GRAN 8 / 16 = 0.
    uint32_t p0, p1;
    wuji_bt_geni_packing(&p0, &p1);
    seW(TX_PACKING0, p0); seW(TX_PACKING1, p1); seW(RX_PACKING0, p0); seW(RX_PACKING1, p1); seW(BYTE_GRAN, 0);
    // RX FIFO depth: geni_se_get_rx_fifo_depth, SE_HW_PARAM_1 bits 21:16, 23:16 from QUP_SE_VERSION_3_10 (0x300a0000).
    const uint32_t ver = rd(gBt->qup, 4);
    gBt->rxDepth = (se(HW_PARAM_1) >> 16) & (ver >= 0x300a0000u ? 0xffu : 0x3fu);
    if (gBt->rxDepth < 4) gBt->rxDepth = 16;                  // DEF_FIFO_DEPTH_WORDS
    seW(RX_WATERMARK, 2);                                     // UART_RX_WM
    seW(RX_RFR_WATERMARK, gBt->rxDepth - 2);
    seW(M_IRQ_EN, se(M_IRQ_EN) | kMIrqEn);
    seW(S_IRQ_EN, se(S_IRQ_EN) | kSIrqEn);
    seW(RX_STALE_CNT, 10u * 16u);                             // DEFAULT_BITS_PER_CHAR * STALE_TIMEOUT
    seW(LOOPBACK_CFG, 0);
    // set_termios: no parity (UART_TX_PAR_EN bit 0, UART_RX_PAR_EN bit 3, PAR_CALC_EN bit 0), CTS ignored (UART_CTS_MASK bit 1),
    // 8 bits, one stop bit, the DFS level through SE_GENI_CLK_SEL and the divider in both serial clock configurations.
    seW(TX_TRANS_CFG, (se(TX_TRANS_CFG) & ~1u) | 2u);
    seW(TX_PARITY_CFG, se(TX_PARITY_CFG) & ~1u);
    seW(RX_TRANS_CFG, se(RX_TRANS_CFG) & ~(1u << 3));
    seW(RX_PARITY_CFG, se(RX_PARITY_CFG) & ~1u);
    seW(TX_WORD_LEN, 8); seW(RX_WORD_LEN, 8); seW(TX_STOP_BIT_LEN, 0);
    seW(CLK_SEL, gBt->level & 7u);
    seW(M_CLK_CFG, (gBt->div << 4) | 1u);                     // CLK_DIV_SHFT 4, SER_CLK_EN
    seW(S_CLK_CFG, (gBt->div << 4) | 1u);
    seW(MANUAL_RFR, 0x80000001u);                             // UART_MANUAL_RFR_EN | UART_RFR_READY
    seW(M_IRQ_CLEAR, ~0u); seW(S_IRQ_CLEAR, ~0u);
    return 0;
}
// qcom_geni_serial_start_rx_fifo: UART_START_READ on the secondary sequencer, parameter 0.
void rxStart() {seW(S_IRQ_CLEAR, ~0u); seW(S_CMD0, 1u << 27);}
// qcom_geni_serial_stop_rx_fifo: cancel, then abort if it is still active.
void rxStop() {
    if (!(se(GENI_STATUS) & S_ACTIVE)) return;
    seW(S_CMD_CTRL, 1u << 2);
    if (!waitSet(S_IRQ_STATUS, S_CMD_CANCEL, 5000) || (se(GENI_STATUS) & S_ACTIVE)) {
        seW(S_CMD_CTRL, 1u << 1); (void)waitSet(S_IRQ_STATUS, S_CMD_ABORT, 5000);
    }
    seW(S_IRQ_CLEAR, ~0u);
}
// qcom_geni_serial_handle_rx_fifo: whole words, the last one partial when RX_LAST (bit 31) gives its byte count (bits 30:28).
unsigned rxPoll() {
    Bt &b = *gBt;
    const uint32_t st = se(RX_FIFO_STATUS), wc = st & 0x1ffffffu;
    unsigned got = 0;
    for (uint32_t i = 0; i < wc; i++) {
        const uint32_t w = se(RX_FIFO);
        unsigned n = 4;
        if (i + 1 == wc && (st & 0x80000000u) && ((st >> 28) & 7u)) n = (st >> 28) & 7u;
        for (unsigned j = 0; j < n; j++, got++)
            if (b.rxLength < sizeof(b.rx)) b.rx[b.rxLength++] = (uint8_t)(w >> (8 * j));
    }
    const uint32_t s = se(S_IRQ_STATUS);
    if (s & kSRxErrors) {b.sErrors |= s & kSRxErrors; seW(S_IRQ_CLEAR, s & kSRxErrors);}
    if (s & ((1u << 26) | (1u << 27))) seW(S_IRQ_CLEAR, s & ((1u << 26) | (1u << 27)));
    b.rxTotal += got;
    wuji_bt_stats[4] = (int32_t)b.rxTotal;
    return got;
}
// qcom_geni_serial_setup_tx + the FIFO fill: SE_UART_TX_TRANS_LEN, UART_START_TX on the main sequencer, words least significant
// byte first, then M_CMD_DONE (or the sequencer idle, in case the status does not latch with SE_IRQ_EN 0).
int txSend(const uint8_t *p, unsigned n) {
    if (!n || n > 64) return -1;
    if (!waitClear(GENI_STATUS, M_ACTIVE, 10000)) return -2;
    seW(M_IRQ_CLEAR, ~0u);
    seW(TX_TRANS_LEN, n);
    seW(M_CMD0, 1u << 27);
    for (unsigned put = 0; put < n;) {
        if (!waitClear(TX_FIFO_STATUS, 0xfffffffu, 20000) && (se(TX_FIFO_STATUS) & 0xfffffffu) >= 8) {
            // The TX command is still active: cancel it, or every later txSend fails its M_ACTIVE wait with -2.
            seW(M_CMD_CTRL, 1u << 2);
            if (!waitSet(M_IRQ_STATUS, M_CMD_CANCEL, 2000)) {seW(M_CMD_CTRL, 1u << 1); (void)waitSet(M_IRQ_STATUS, M_CMD_ABORT, 2000);}
            seW(M_IRQ_CLEAR, ~0u);
            return -3;
        }
        uint32_t w = 0;
        for (unsigned j = 0; j < 4 && put < n; j++, put++) w |= (uint32_t)p[put] << (8 * j);
        seW(TX_FIFO, w);
    }
    // n bytes at >= 115200 baud take < 6 ms; 50 ms is generous.
    for (unsigned i = 0; i < 50000; i++) {
        const uint32_t m = se(M_IRQ_STATUS);
        if ((m & M_CMD_DONE) || !(se(GENI_STATUS) & M_ACTIVE)) {seW(M_IRQ_CLEAR, m); return 0;}
        IODelay(1);
    }
    WUJI_LOG("wuji bt: TX not done: status %#x m_irq %#x tx %#x\n", se(GENI_STATUS), se(M_IRQ_STATUS), se(TX_FIFO_STATUS));
    seW(M_CMD_CTRL, 1u << 2);
    if (!waitSet(M_IRQ_STATUS, M_CMD_CANCEL, 2000)) {seW(M_CMD_CTRL, 1u << 1); (void)waitSet(M_IRQ_STATUS, M_CMD_ABORT, 2000);}
    seW(M_IRQ_CLEAR, ~0u);
    return -4;
}
void hexLine(char *line, size_t cap, const uint8_t *b, unsigned n) {
    size_t used = 0;
    line[0] = 0;
    for (unsigned i = 0; i < n && used + 4 <= cap; i++) {
        static const char digits[16] __attribute__((section("__DATA_CONST,__const"))) =
            {'0', '1', '2', '3', '4', '5', '6', '7', '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};
        line[used++] = digits[b[i] >> 4]; line[used++] = digits[b[i] & 15]; line[used++] = ' '; line[used] = 0;
    }
}
// The label is part of the format, so it stays in __DATA_CONST with it (WujiLog.h).
#define HEXLOG(what, buf, len) do { \
    const uint8_t *hx_ = (buf); const unsigned hn_ = (len); \
    for (unsigned ho_ = 0; ho_ < hn_; ho_ += 24) { \
        char hl_[3 * 24 + 1]; hexLine(hl_, sizeof hl_, hx_ + ho_, hn_ - ho_ < 24 ? hn_ - ho_ : 24); \
        WUJI_LOG("wuji bt: " what " +%03u: %s\n", ho_, hl_); \
    } \
} while (0)
// Sends one H4 command and waits for the first complete event; the event is left at gBt->rx[0..length).
int hciCommand(const uint8_t *cmd, unsigned n, unsigned timeoutMs, unsigned *length) {
    Bt &b = *gBt;
    b.rxLength = 0;
    *length = 0;
    const int err = txSend(cmd, n);
    if (err) {WUJI_LOG("wuji bt: TX %d\n", err); return -1;}
    const uint64_t end = nowUs() + 1000ull * timeoutMs;
    while (nowUs() < end) {
        (void)rxPoll();
        size_t start = 0;
        const size_t len = wuji_bt_h4_event(b.rx, b.rxLength, &start);
        if (len) {
            if (start) {memmove(b.rx, b.rx + start, len); WUJI_LOG("wuji bt: %u bytes before the event\n", (unsigned)start);}
            b.rxLength = (unsigned)len;
            *length = (unsigned)len;
            return 0;
        }
        if (b.rxLength == sizeof(b.rx)) break;
        IOSleep(1);
    }
    if (b.rxLength) HEXLOG("unframed", b.rx, b.rxLength);
    WUJI_LOG("wuji bt: no event: %u bytes, s_errors %#x status %#x rx %#x\n", b.rxLength, b.sErrors, se(GENI_STATUS),
             se(RX_FIFO_STATUS));
    return -2;
}

// sheng loopbackCheck (:331-350): GENI's internal loopback (TX to RX and RFR to CTS) before any pin is a UART pin, so the clocks,
// FIFO, packing and sequencer commands are checked without the controller.
int loopback() {
    static const uint8_t pattern[16] __attribute__((section("__DATA_CONST,__const"))) =
        {0x01, 0x55, 0xaa, 0x00, 0xff, 0x04, 0x0e, 0x7e, 0x81, 0x42, 0x24, 0x18, 0x10, 0x20, 0x40, 0x80};
    Bt &b = *gBt;
    seW(LOOPBACK_CFG, 3);
    b.rxLength = 0;
    rxStart();
    int err = txSend(pattern, sizeof(pattern));
    const uint64_t end = nowUs() + 50000;
    while (!err && b.rxLength < sizeof(pattern) && nowUs() < end) {if (!rxPoll()) IODelay(100);}
    const bool match = b.rxLength == sizeof(pattern) && !memcmp(b.rx, pattern, sizeof(pattern));
    WUJI_LOG("wuji bt: loopback: tx %d, %u of %u bytes back, match %d, s_errors %#x\n", err, b.rxLength,
             (unsigned)sizeof(pattern), match, b.sErrors);
    if (!match && b.rxLength) HEXLOG("loopback", b.rx, b.rxLength);
    rxStop();
    seW(LOOPBACK_CFG, 0);
    (void)rxPoll();
    b.rxLength = 0; b.rxTotal = 0; b.sErrors = 0;
    return match ? 0 : -1;
}

// ---- power: RPMh votes (TouchProbe.cpp :388-463), BT_EN (TouchProbe.cpp :748-760) ----

struct RhLayout {uint32_t wait, control, status, enable, msgid, addr, data, cmd_status, cmd_stride;};
const RhLayout kRhV2 __attribute__((section("__DATA_CONST,__const"))) = {0x10, 0x14, 0x18, 0x1c, 0x30, 0x34, 0x38, 0x3c, 20};
const RhLayout kRhV3 __attribute__((section("__DATA_CONST,__const"))) = {0x20, 0x24, 0x28, 0x2c, 0x34, 0x38, 0x3c, 0x40, 24};
constexpr uint32_t kTcsOff = 0xd00, kTcsStride = 0x2a0, kActiveN = 3, kDrv = 2, kWriteAck = 8u | (1u << 8) | (1u << 16);
// kind 0: SMPS (voltage, enable; the mode is left alone), 1: LDO (voltage, mode 7 = PMIC5 HPM as TouchProbe, enable), 2: VRM clock
// (enable at +4, clk-rpmh.c CLK_RPMH_VRM_EN_OFFSET), 3: the same clock under its older cmd-db name, voted only when the kind 2
// name is not in cmd-db. mV from the bt_peach *-config minimums.
struct Vote {char name[8]; uint16_t mv; uint8_t kind;};
const Vote kVotes[] __attribute__((section("__DATA_CONST,__const"))) = {
    {"S2J_E1", 892, 0},    // bt-vdd-aon / bt-vdd-dig / bt-vdd-rfa0p75 (0x45c)
    {"S1J_E1", 892, 0},    // bt-vdd-wlan-aon (0x45b)
    {"S7F_E0", 1328, 0},   // bt-vdd-rfa1p25 (0x44f)
    {"S8F_E0", 1876, 0},   // bt-vdd-rfa1p8 (0x450)
    {"L6K_E1", 1800, 1},   // bt-ant-ldo (0x464)
    {"L3G_E0", 1200, 1},   // bt-vdd12-io (0x458)
    {"L2G_E0", 1800, 1},   // bt-vdd18-aon (0x457)
    // bt_rf_clk1 = rpmhcc RPMH_RF_CLK1. On SM8850 its cmd-db name is "C1A_E0" (UniXNU-pudding scripts/pudding_wifi.c:588, same
    // SoC and same WCN7860; wuji WujiWifi.c wifi_c1a); "rfclka1" is the pre-SM8750 clk-rpmh.c name, kept as the fallback.
    {"C1A_E0", 0, 2},
    {"rfclka1", 0, 3},
};
uint16_t db16(uint32_t off) {return (uint16_t)(rd(gBt->db, off & ~3u) >> (8u * (off & 3u)));}
int rhLookup(const char *res, uint32_t *address) {
    uint32_t key[2] = {0, 0};
    for (unsigned i = 0; i < 8 && res[i]; i++) key[i / 4] |= (uint32_t)(uint8_t)res[i] << (8u * (i % 4));
    unsigned matches = 0;
    for (unsigned i = 0; i < 8; i++) {
        const uint32_t h = 8u + 16u * i;
        const unsigned slave = db16(h);
        if (!slave) break;
        const uint32_t entries = 144u + db16(h + 2);
        const unsigned count = db16(h + 6);
        if ((entries & 3u) || entries + count * 24u > kCmdDbSize) {WUJI_LOG("wuji bt: cmd-db slave header %u malformed\n", i); return -1;}
        for (unsigned j = 0; j < count; j++) {
            const uint32_t e = entries + 24u * j;
            if (rd(gBt->db, e) != key[0] || rd(gBt->db, e + 4) != key[1]) continue;
            const uint32_t addr = rd(gBt->db, e + 16);
            WUJI_LOG("wuji bt: cmd-db %s addr=%#x slave=%u\n", res, addr, slave);
            if (slave == 4 && ((addr >> 16) & 7u) == 4 && !(addr & 15u)) {*address = addr; matches++;}
        }
    }
    if (matches != 1) {WUJI_LOG("wuji bt: cmd-db %s: %u VRM matches; not voting\n", res, matches); return -2;}
    return 0;
}
bool rhSync(uint32_t off, uint32_t v) {
    wr(gBt->rsc, off, v);
    for (unsigned i = 0; i < 1000; i++) {if (rd(gBt->rsc, off) == v) return true; IODelay(1);}
    WUJI_LOG("wuji bt: RSC readback %#x want %#x got %#x\n", off, v, rd(gBt->rsc, off));
    return false;
}
// TouchProbe.cpp rpmhVote with n (<= 3) commands: a free ACTIVE TCS of apps DRV 2, fire and forget with completion polled.
int rhSend(const RhLayout *L, const char *res, const uint32_t *addrs, const uint32_t *vals, unsigned n) {
    const Window &r = gBt->rsc;
    int chosen = -1;
    for (unsigned t = 0; t < kActiveN; t++) {
        const uint32_t b = kTcsOff + t * kTcsStride;
        const uint32_t st = rd(r, b + L->status), ctl = rd(r, b + L->control), en = rd(r, b + L->enable), wt = rd(r, b + L->wait);
        if (chosen < 0 && st != 0 && st != 0xffffffffu && !ctl && !en && !wt && !(rd(r, kTcsOff + 4) & (1u << t))) chosen = (int)t;
    }
    if (chosen < 0) {WUJI_LOG("wuji bt: %s: no free ACTIVE TCS; not voting\n", res); return -4;}
    const unsigned t = (unsigned)chosen;
    const uint32_t b = kTcsOff + t * kTcsStride, bit = 1u << t, irqEn = rd(r, kTcsOff), mask = (1u << n) - 1;
    if (!rhSync(kTcsOff, irqEn & ~bit)) return -5;
    int rc = 0;
    for (unsigned c = 0; c < n && !rc; c++) {
        const uint32_t cmd = b + c * L->cmd_stride;
        if (!rhSync(cmd + L->msgid, kWriteAck) || !rhSync(cmd + L->addr, addrs[c]) || !rhSync(cmd + L->data, vals[c])) rc = -6;
    }
    if (!rc && (!rhSync(b + L->wait, mask) || !rhSync(b + L->enable, mask) || !rhSync(b + L->control, 0) ||
                !rhSync(b + L->control, 1u << 16)))
        rc = -7;
    bool done = false; uint32_t cs[3] = {};
    const bool triggered = !rc;
    if (triggered) wr(r, b + L->control, (1u << 16) | (1u << 24));   // TouchProbe: trigger
    for (unsigned us = 0; us < 100000 && !done && !rc; us++) {
        bool all = true;
        for (unsigned c = 0; c < n; c++) {cs[c] = rd(r, b + L->cmd_status + c * L->cmd_stride); all &= cs[c] != 0xffffffffu && (cs[c] & 0x10100u) == 0x10100u;}
        done = all && rd(r, b + L->status) != 0;
        if (!done) IODelay(1);
    }
    WUJI_LOG("wuji bt: %s vote TCS%u rc=%d done=%d cmd-status=%#x/%#x/%#x\n", res, t, rc, done, cs[0], cs[1], cs[2]);
    // TouchProbe.cpp rpmhVote returns -8 here without touching the TCS: a triggered transfer that has not completed is not torn
    // down under the RSC (the TCS stays claimed, so later votes pick another). Only a set-up that never triggered is undone.
    if (triggered && !done) return -8;
    (void)rhSync(b + L->control, 1u << 16); (void)rhSync(b + L->control, 0); (void)rhSync(b + L->enable, 0); (void)rhSync(b + L->wait, 0);
    wr(r, kTcsOff + 8, bit);
    (void)rhSync(kTcsOff, irqEn);
    return rc;
}
int rpmhVotes() {
    NEXT("apps RSC DRV 2", kRsc);
    if (!mapWindow(gBt->rsc, kRsc, 0x10000) || !mapWindow(gBt->db, kCmdDb, kCmdDbSize)) return -1;
    const uint32_t id = rd(gBt->rsc, 0), config = rd(gBt->rsc, 0x0c);
    const unsigned major = (id >> 16) & 0xffu, ntcs = (config >> (6u * kDrv)) & 0x3fu, ncpt = (config >> 27) & 0x1fu;
    const RhLayout *L = major >= 3 ? &kRhV3 : (major == 2 ? &kRhV2 : nullptr);
    if (!L || ntcs < kActiveN || ntcs > 16 || ncpt < 3 || ncpt > 16) {WUJI_LOG("wuji bt: RSC id=%#x config=%#x not known\n", id, config); return -2;}
    NEXT("cmd-db", kCmdDb);
    if (rd(gBt->db, 4) != 0x0c0330dbu) {WUJI_LOG("wuji bt: cmd-db magic %#x\n", rd(gBt->db, 4)); return -3;}
    int failed = 0;
    bool clockFound = false;
    for (const Vote &v : kVotes) {
        if (v.kind == 3 && clockFound) continue;
        char name[9] = {};
        memcpy(name, v.name, sizeof(v.name));
        uint32_t address = 0;
        if (rhLookup(name, &address)) {if (v.kind != 2) failed++; continue;}   // kind 2 missing: its kind 3 name follows
        if (v.kind == 2) clockFound = true;
        uint32_t addrs[3], vals[3];
        unsigned n = 0;
        if (v.kind < 2) {addrs[n] = address + 0; vals[n++] = v.mv;}        // VRM voltage (mV)
        if (v.kind == 1) {addrs[n] = address + 8; vals[n++] = 7;}           // VRM mode: HPM
        addrs[n] = address + 4; vals[n++] = 1;                               // VRM enable
        if (rhSend(L, name, addrs, vals, n)) failed++;
    }
    return failed ? -10 - failed : 0;
}
// ---- SPMI bus 1 (pandora 0255 ps_apid, 0247 pandora_spmi_read, 0252 pandora_spmi_write) ----

// Finds BT_EN's APID among bus 1's and maps its observer channel, and its read-write channel when EE 0 owns it. Reads only.
int spmiSetup() {
    Bt &b = *gBt;
    NEXT("SPMI arbiter core", kSpmiCore);
    if (!mapWindow(b.spmiCore, kSpmiCore, 0x1000)) return -1;
    const uint32_t version = rd(b.spmiCore, 0), base = rd(b.spmiCore, 4) & 0x1fffu, count = rd(b.spmiCore, 8) & 0x1fffu;
    WUJI_LOG("wuji bt: SPMI arbiter %#x, bus 0 APIDs %u, bus 1 APIDs %u\n", version, base, count);
    if (version < 0x80000000u || !base || !count || base + count > kSpmiMaxApids) return -2;
    NEXT("SPMI APID map and bus 1 owner table", kSpmiOwn1);
    if (!mapWindow(b.spmiMap, kSpmiMap, 4 * kSpmiMaxApids) || !mapWindow(b.spmiOwn, kSpmiOwn1, 0x8000)) return -1;
    // ps_apid: the first mapping of the PPID, replaced by one EE 0 owns.
    int apid = -1;
    unsigned owner = 7;
    for (uint32_t i = base; i < base + count; i++) {
        const uint32_t map = rd(b.spmiMap, 4 * i);
        if (!map || (map & 0x1fffu) != kBtEnPpid) continue;
        const unsigned o = rd(b.spmiOwn, 4 * (i - base)) & 7u;
        if (apid < 0 || o == 0) {apid = (int)i; owner = o;}
    }
    WUJI_LOG("wuji bt: BT_EN PPID %#x (bus 1) -> APID %d, owner EE %u\n", kBtEnPpid, apid, owner);
    if (apid < 0) return -3;
    const uint64_t obs = kSpmiObs + 0x20ull * (uint64_t)apid;
    NEXT("SPMI observer channel of BT_EN", obs);
    if (!mapWindow(b.spmiObs, obs & ~0xfffull, 0x1000)) return -1;
    b.spmiObsOff = (uint32_t)(obs & 0xfffu);
    if (owner == 0) {
        const uint64_t ch = kSpmiChnls + 0x200ull * (uint64_t)apid;
        if (!mapWindow(b.spmiChnl, ch & ~0xfffull, 0x1000)) return -1;
        b.spmiChnlOff = (uint32_t)(ch & 0xfffu);
    }
    return 0;
}
// pandora_spmi_read, one byte: EXT_READL (opcode 1 << 27) on the observer channel, STATUS +0x08 (bit 0 done, 1-3 failed),
// RDATA0 +0x18.
int spmiRead8(uint8_t reg, uint8_t *value) {
    const Window &w = gBt->spmiObs;
    const uint32_t off = gBt->spmiObsOff;
    if (!w.va) return -1;
    wr(w, off, (1u << 27) | ((uint32_t)reg << 4));
    for (unsigned i = 0; i < 1000; i++) {
        const uint32_t st = rd(w, off + 0x08);
        if (st & 1u) {
            if (st & 0x0eu) return -4;
            *value = (uint8_t)rd(w, off + 0x18);
            return 0;
        }
        IODelay(1);
    }
    return -5;
}
// pandora_spmi_write, one byte: WDATA0 +0x10, then EXT_WRITEL (opcode 0) at +0, STATUS +0x08 (bit 0 done, 1-6 failed).
// -3 when EE 0 does not own the peripheral (as Linux and pandora refuse).
int spmiWrite8(uint8_t reg, uint8_t value) {
    const Window &w = gBt->spmiChnl;
    const uint32_t off = gBt->spmiChnlOff;
    if (!w.va) return -3;
    wr(w, off + 0x10, value);
    wr(w, off, (uint32_t)reg << 4);
    for (unsigned i = 0; i < 1000; i++) {
        const uint32_t st = rd(w, off + 0x08);
        if (st & 1u) return (st & 0x7eu) ? -5 : 0;
        IODelay(1);
    }
    return -6;
}

// Stage: 0 as found, 1 after the high write. Returns the read error, or -7 when the peripheral is not an LV/MV PMIC GPIO (TYPE
// 0x04 = 0x10, SUBTYPE 0x05 = 0x10-0x13, Linux pinctrl-spmi-gpio PMIC_GPIO_TYPE / PMIC_GPIO_SUBTYPE_GPIO_LV..MV_VIN3): the writes
// below use the LV/MV register layout, as TouchProbe.cpp's avdd does.
int btEnDump(unsigned stage) {
    static const uint8_t regs[10] __attribute__((section("__DATA_CONST,__const"))) = {0x04, 0x05, 0x08, 0x10, 0x40, 0x41, 0x42, 0x44, 0x45, 0x46};
    uint8_t v[10] = {};
    int err = 0;
    for (unsigned i = 0; i < 10 && !err; i++) err = spmiRead8(regs[i], &v[i]);
    WUJI_LOG("wuji bt: BT_EN PMH0104 GPIO 5 (ppid %#x) [%u]: err %d 04=%02x 05=%02x 08=%02x 10=%02x 40=%02x 41=%02x 42=%02x 44=%02x "
             "45=%02x 46=%02x\n", kBtEnPpid, stage, err, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9]);
    if (err) return err;
    return (v[0] == 0x10 && v[1] >= 0x10 && v[1] <= 0x13) ? 0 : -7;
}
// TouchProbe.cpp avdd order (Linux pinctrl-spmi-gpio LV/MV): DIG_VIN_CTL 0x41 = 1 (power-source 1), DIG_PULL_CTL 0x42 = 5
// (bias-disable), DIG_OUT_SOURCE_CTL 0x44 (bit 7 = level), MODE_CTL 0x40 = 1 (output), EN_CTL 0x46 = 0x80.
// Low: the whole configuration with the level 0. High: only the level.
int btEnWrite(uint8_t reg, uint8_t value) {
    const int err = spmiWrite8(reg, value);
    if (err) WUJI_LOG("wuji bt: BT_EN write %#x=%#x failed %d\n", reg, value, err);
    return err;
}
int btEnable(bool high) {
    if (high) return btEnWrite(0x44, 0x80);
    int err = btEnWrite(0x41, 0x01);
    if (!err) err = btEnWrite(0x42, 0x05);
    if (!err) err = btEnWrite(0x44, 0x00);
    if (!err) err = btEnWrite(0x40, 0x01);
    if (!err) err = btEnWrite(0x46, 0x80);
    return err;
}

// ---- controller ----

int controller() {
    Bt &b = *gBt;
    // hci_qca.c qca_setup: version first at the 115200 start-up rate (btqca.c qca_read_soc_version), then HCI_Reset.
    static const uint8_t version[5] __attribute__((section("__DATA_CONST,__const"))) = {0x01, 0x00, 0xfc, 0x01, 0x19};
    static const uint8_t reset[4] __attribute__((section("__DATA_CONST,__const"))) = {0x01, 0x03, 0x0c, 0x00};
    unsigned length = 0;
    for (unsigned attempt = 1; attempt <= 3; attempt++) {
        if (hciCommand(version, sizeof(version), 1000, &length)) continue;
        HEXLOG("version event", b.rx, length);
        const uint8_t *ret = nullptr; size_t retLength = 0;
        struct wuji_bt_qca_version v = {};
        if (wuji_bt_cmd_complete(b.rx, length, 0xfc00, &ret, &retLength) >= 0 && !wuji_bt_qca_version(ret, retLength, &v)) {
            wuji_bt_stats[6] = (int32_t)v.soc_id; wuji_bt_stats[7] = (int32_t)v.product_id;
            WUJI_LOG("wuji bt: QCA product %#x soc %#x rom %#x patch %#x\n", v.product_id, v.soc_id, v.rom_ver, v.patch_ver);
            wuji_bt_stats[0] = 9;
        }
        break;
    }
    for (unsigned attempt = 1; attempt <= 3; attempt++) {
        if (hciCommand(reset, sizeof(reset), 1000, &length)) {WUJI_LOG("wuji bt: HCI_Reset attempt %u: no event\n", attempt); continue;}
        HEXLOG("reset event", b.rx, length);
        const int status = wuji_bt_cmd_complete(b.rx, length, 0x0c03, nullptr, nullptr);
        if (status < 0) continue;
        wuji_bt_stats[5] = 0x100 | status;
        WUJI_LOG("wuji bt: HCI_Reset status %#x\n", status);
        return status ? -2 : 0;
    }
    return -1;
}

int run() {
    Bt &b = *gBt;
    wuji_bt_stats[0] = 1;
    NEXT("GCC (wrapper 3 votes)", kGcc + kGccVote);
    if (!mapWindow(b.gcc, kGcc, kGccSize)) return fail(1);
    for (unsigned i = 0; i < 5; i++) if (!mapWindow(b.pin[i], kTlmm + 0x1000ull * kPins[i], 0x1000)) return fail(1);
    NEXT("TLMM GPIO 18 and 24-27", kTlmm + 0x1000ull * kCts);
    pinsDump(0);
    wuji_bt_stats[0] = 2;
    if (clocks()) return fail(2);
    NEXT("QUP wrapper 3", kQup);
    if (!mapWindow(b.qup, kQup, 0x2000)) return fail(3);
    const uint32_t qupVersion = rd(b.qup, 4);
    wuji_bt_stats[3] = (int32_t)qupVersion;
    NEXT("SE5 (UART) registers", kSe);
    if (!mapWindow(b.se, kSe, 0x4000)) return fail(3);
    seDump(0);
    const uint32_t fw = se(FW_REVISION);
    wuji_bt_stats[1] = (int32_t)fw;
    WUJI_LOG("wuji bt: QUP version %#x, SE5 protocol %u (2 = UART), FIFO interface disabled %u\n", qupVersion, (fw >> 8) & 0xffu,
             se(IF_DISABLE) & 1u);
    // sheng :375-376: QUP >= 2.5 and the UART protocol (2) loaded in the SE; FIFO mode needs the FIFO interface.
    if (qupVersion < 0x20050000u || ((fw >> 8) & 0xffu) != 2 || (se(IF_DISABLE) & 1u)) return fail(3);
    wuji_bt_stats[0] = 4;
    NEXT("GCC page 0x1a8000, SE5 branch (read)", kGcc + kSe5Cbcr);
    if (se5Branch()) return fail(4);
    NEXT("SE5 RCG and its DFS levels (reads)", kGcc + kSe5Rcg);
    if (pickClock(kInitBaud)) return fail(4);
    NEXT("SE5 FIFO-mode set-up (writes)", kSe);
    if (seSetup()) return fail(5);
    seDump(1);
    wuji_bt_stats[0] = 5;
    if (loopback()) return fail(6);
    wuji_bt_stats[0] = 6;
    // BT_EN reachable before anything is powered: its bus 1 APID, EE 0 ownership, an LV/MV PMIC GPIO (reads only). A failure here
    // leaves every rail and pin as found.
    if (const int e = spmiSetup()) {WUJI_LOG("wuji bt: SPMI bus 1 set-up for BT_EN -> %d\n", e); return fail(7);}
    if (const int e = btEnDump(0)) {WUJI_LOG("wuji bt: BT_EN not readable or not an LV/MV PMIC GPIO (%d); not written\n", e); return fail(7);}
    if (!b.spmiChnl.va) {WUJI_LOG("wuji bt: BT_EN is not EE 0's to write; nothing powered\n"); return fail(7);}
    // Power. The touch thread votes through the same DRV's TCSs once, about 20 s after its start; this thread starts 60 s in
    // (kStartDelayS), so the two never pick a TCS at the same time unless wuji-touch-delay moves the touch past 60 s. WujiWifi.c
    // (wuji-f 0x2) also votes on apps DRV 2 under its own static mutex, which this file cannot take: with 0x2 and 0x80 both set
    // a TCS can be picked by both (same rails, S2J/S1J/S7F/S8F/L3G/L2G, and the RF clock); run one of the two per boot until a
    // shared RPMh lock exists.
    const int votes = rpmhVotes();
    WUJI_LOG("wuji bt: supply and clock votes -> %d\n", votes);
    if (votes) return fail(7);
    wuji_bt_stats[0] = 7;
    // sheng powerOn (:367-369, :382-384): UART pins as GPIOs with Android's default pulls, BT_EN low 100 ms, high, settle, then the
    // UART function with the active pulls.
    NEXT("UART pins as GPIOs", kTlmm + 0x1000ull * kCts);
    gpio(b.pin[1], 0, 0, 2, -1); gpio(b.pin[2], 0, 1, 2, -1); gpio(b.pin[3], 0, 3, 2, -1); gpio(b.pin[4], 0, 1, 2, -1);
    NEXT("BT_EN low (SPMI writes)", kBtEnPpid);
    if (btEnable(false)) return fail(8);
    IOSleep(100);
    NEXT("BT_EN high (SPMI write)", kBtEnPpid);
    if (btEnable(true)) return fail(8);
    (void)btEnDump(1);
    IOSleep(100);
    wuji_bt_stats[0] = 8;
    pinsDump(1);   // GPIO 18 (SW_CTRL) input high once the controller is up
    NEXT("UART pins to the QUP function (kUartFunc, unverified)", kTlmm + 0x1000ull * kCts);
    gpio(b.pin[1], kUartFunc, 0, 2, -1); gpio(b.pin[2], kUartFunc, 1, 2, -1); gpio(b.pin[3], kUartFunc, 3, 2, -1);
    gpio(b.pin[4], kUartFunc, 0, 2, -1);
    pinsDump(2);
    rxStart();
    IOSleep(20);
    (void)rxPoll();
    if (b.rxLength) HEXLOG("before the first command", b.rx, b.rxLength);   // sheng :389-393
    const int err = controller();
    seDump(2);
    rxStop();
    WUJI_LOG("wuji bt: milestone 1 -> %d (rx %u bytes, s_errors %#x); controller left powered\n", err, b.rxTotal, b.sErrors);
    if (err) return fail(10);
    wuji_bt_stats[0] = 10;
    return 0;
}

void btThread(void *, wait_result_t) {
    IOSleep(kStartDelayS * 1000);
    gBt = static_cast<Bt *>(IOMallocZeroData(sizeof(Bt)));
    if (!gBt) {(void)fail(1); return;}
    (void)run();
    // Windows stay mapped (boot lifetime), as TouchProbe's; the controller stays on for the next milestone's firmware download.
}
}

extern "C" void wuji_bt_start(void) {
    uint32_t features = 0;
    static const char kArg[] __attribute__((section("__DATA_CONST,__const"))) = "wuji-f";
    if (!PE_parse_boot_argn(kArg, &features, sizeof features) || !(features & WUJI_F_BLUETOOTH)) return;
    uint32_t expected = 0;
    if (!__atomic_compare_exchange_n(&gStarted, &expected, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    thread_t thread = nullptr;
    if (kernel_thread_start(btThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else (void)fail(1);
}
