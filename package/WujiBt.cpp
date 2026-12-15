// SPDX-License-Identifier: BSD-2-Clause-Patent
// wuji Bluetooth, milestone 3 (wuji-f bit 0x80): the official QcaBluetooth core brings the controller up (qbt_create and
// qbt_boot_variant: Linux btqca.c qca_read_soc_version, the peripheral and 0xfc48 switch to 3.2 Mbaud, rampatch and NVM download,
// HCI_Reset, BD address) over this board's UART, then reads the local version and BD_ADDR through qbt's host path.
// Nothing here runs while the bit is clear, nor while Wi-Fi (wuji-f 0x2) is on: both radios vote the same WCN rails
// and RF clock on apps RSC DRV 2 under separate locks until one WCN power owner exists (sheng WcnPower.h shape). One kernel
// thread, polled FIFO mode, no interrupts, no DMA, no SMMU: QcaBluetooth's qbt_geni (DMA, IRQ 619, wake TLMM 27, the QUP 3
// stream 0x4c3) is the next step.
//
// Hardware, from wuji's Android devicetree (captures/wuji-gpu/wuji.dts) and the SM8850 Linux pin (Xlie-Electronic-Customs/linux
// 0eca928, kaanapali.dtsi / gcc-kaanapali.c / pinctrl-kaanapali.c):
// - Controller: the WCN7860 "peach" combo chip (bt_peach, compatible qcom,peach-bt; Wi-Fi is the same chip on PCIe, cnss-peach,
//   supported-ids 0x110e). Its BT side is on the HS-UART alias hsuart0 = qupv3_se18_4uart, qcom,msm-geni-serial-hs at 0x01994000
//   (Linux uart18: QUPv3 wrapper 3 at 0x019c0000, SE5), GIC SPI 0x24b (= 587), wake byte 0xfd on TLMM 27 (IBS). Pins: CTS 24,
//   RTS 25, TX 26, RX 27, function qup3_se5 when active (pinctrl-kaanapali.c PINGROUP(24..27, qup3_se5, ...): function 1),
//   "gpio" in the default state (pulls: CTS none, RTS down, TX up, RX down; active RX none).
// - Enable: qcom,bt-reset-gpio = PMH0104 (SPMI SID 9) GPIO 5 (pinctrl@8800, bt_uwb_en: function normal, power-source 1,
//   bias-disable, output). Not a TLMM pin, unlike sheng's GPIO 81. PMH0104 sits on SPMI BUS 1 (wuji.dts spmi1_bus spmi@c437000,
//   chnl_owner 0x0c43b000), which ButtonProbe.cpp's wuji_spmi_read8/write8 cannot reach (they search bus 0's APIDs and owner table
//   only, so they would return -2): this file carries its own bus-aware copy of data-a-live's v8 arbiter access (spmiSetup below),
//   and writes the pin in the register order TouchProbe.cpp uses for the touch avdd switch (PMH0110 GPIO 8).
//   qcom,bt-sw-ctrl-gpio = TLMM 18 (read only).
// - Supplies (bt_peach *-supply, voted on through the apps RSC as TouchProbe.cpp's rpmhVote votes L4B_E0): S2J_E1 (aon, dig,
//   rfa0p75), S1J_E1 (bt-vdd-wlan-aon), S7F_E0 (rfa1p25), S8F_E0 (rfa1p8), L6K_E1 (ant-ldo), L3G_E0 (vdd12-io), L2G_E0
//   (vdd18-aon); minimum voltages from the *-config properties. Clock: rpmhcc 6 = RPMH_RF_CLK1 ("bt_rf_clk1"), cmd-db C1A_E0.
// - UART clock: gcc_qupv3_wrap3_s5_clk (vote 0x52018 bit 17, branch 0xa8630) from gcc_qupv3_wrap3_s5_clk_src (RCG 0xa8640,
//   GPLL0 even = source 6). apfs-107/110 found the RCG in manual mode at XO (DFS off), so the old DFS-level picker had no 115200
//   rate: the root is now programmed the official way (Sm8850Platform/Sm8850GeniUart.c, from Sm8550GeniUart.c).
//
// Reused code and where it comes from (the user's rule: official first, reuse, don't rewrite):
// - Protocol: UniXNU/QcaBluetooth (catalog a474093, + patches/QcaBluetooth/0001: qbt_boot_variant, the Peach names and the
//   BRAHMA peripheral baud from the SM8850 Linux pin): qbt_create/qbt_boot_variant/qbt_get_info through the qbt_platform
//   callbacks below; Linux btqca.c stays byte-identical. The callbacks follow sheng package/BluetoothProbe.cpp (639d6a0) worker().
// - Sequence and staging: sheng BluetoothProbe.cpp powerOn(): UART pins as GPIOs with their pulls, enable low, enable high, then
//   the UART function; the internal loopback check before the controller is used (loopbackCheck, SE_UART_LOOPBACK_CFG 0x22c = 3);
//   version range check of the wrapper (wrapper.va[1] >= 0x20050000) and protocol check (((fw >> 8) & 255) == 2); the BD address
//   (address(), WujiBtCore.c wuji_bt_address).
// - UART clock and votes: UniXNU-sm8550-common kits/Sm8550Platform Sm8550GeniUart.c / Sm8550Gcc.c (2dc650c) as
//   Sm8850Platform/Sm8850GeniUart.c / Sm8850Gcc.c (root 0xa8640, vote 0x52018 bit 17 and wrapper 3 bus bits 8-11).
// - GENI FIFO programming: Linux drivers/tty/serial/qcom_geni_serial.c (port_setup, set_termios, start_rx, stop_rx, handle_rx,
//   the FIFO TX) and drivers/soc/qcom/qcom-geni-se.c; flow control and the RFR states as QcaBluetooth src/qbt_geni.c
//   (rfr(), qbt_geni_set_flow, qbt_geni_set_rate's divider and 1% check: WujiBtCore.c wuji_bt_clk_div).
// - Register windows, first-access logging, TLMM pin writes: wuji package/TouchProbe.cpp mapWindow/rd/wr/next/gpio.
// - RPMh votes: TouchProbe.cpp (rhLookup, rhSync, rpmhVote), parameterised by resource and commands.
// - PMIC GPIO writes: TouchProbe.cpp (avdd). SPMI v8 on bus 1: data-a-live xnu/patches/0255-therm-gpio.patch ps_apid
//   (:42-89: bus 1's APIDs numbered after bus 0's, FEATURES +4/+8, one APID->PPID map, an owner table per bus indexed from the
//   bus's first APID), 0247-therm-read.patch pandora_spmi_read (:69-87, observer 0x0c4c0000 + 0x20 * APID) and
//   0252-therm-tm-setup.patch pandora_spmi_write (:117-175, chnls 0x0c900000 + 0x200 * APID).
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSData.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include "WujiLog.h"
#include "WujiBt.h"
#include "Sm8850Platform/Sm8850GeniUart.h"
#include "qbt.h"

extern "C" {
volatile int32_t wuji_bt_stats[8];
}

namespace {
constexpr uint64_t kGcc = 0x00100000, kGccSize = 0xb0000, kSe = SM8850_UART18_BASE, kQup = SM8850_QUP3_BASE, kTlmm = 0x0f100000;
constexpr uint64_t kRsc = 0x18920000, kCmdDb = 0x81c60000;
constexpr uint32_t kCmdDbSize = 0x20000;
// gcc-kaanapali.c: wrapper 3 m_ahb/s_ahb/core/core_2x are bits 8-11 of 0x52018 and s5 is bit 17 (Sm8850Gcc.c votes them); their
// branches, from wuji's UEFI ClockDxe and data-a-live pandora_amp.c, are polled after the vote. apfs-107 read the vote word
// 0x7c00000 -> 0x7c21f00.
constexpr uint32_t kGccVote = 0x52018;
const uint32_t kWrap3Branches[4] __attribute__((section("__DATA_CONST,__const"))) = {0x233f0, 0x233f4, 0x233f8, 0x2340c};
constexpr uint32_t kSe5Cbcr = 0xa8630, kSe5Rcg = 0xa8640;   // gcc_qupv3_wrap3_s5_clk halt_reg, its clk_src cmd_rcgr
constexpr uint32_t kBtEnPpid = 0x98c;   // PMH0104 (SID 9) GPIO 5: pinctrl@8800 holds GPIO 1 at 0x88; on SPMI bus 1
// SPMI arbiter v8 (ButtonProbe.cpp header; pandora 0128/0252/0255): core (FEATURES +4 bus 0 APIDs, +8 bus 1 APIDs, 13 bits), the
// shared APID->PPID map, bus 1's owner table, EE 0's observer channels, the read-write channels.
constexpr uint64_t kSpmiCore = 0x0c400000, kSpmiMap = 0x0c403000, kSpmiOwn1 = 0x0c43b000, kSpmiObs = 0x0c4c0000,
                   kSpmiChnls = 0x0c900000;
constexpr uint32_t kSpmiMaxApids = 8192;
constexpr unsigned kSwCtrl = 18, kCts = 24, kRts = 25, kTx = 26, kRx = 27;
// TLMM function of qup3_se5 on GPIO 24-27: pinctrl-kaanapali.c (Xlie 0eca928) PINGROUP(24..27, qup3_se5, ...) puts it first
// after msm_mux_gpio, so 1 (kaanapali.dtsi qup_uart18_default / _cts_rts use function "qup3_se5").
constexpr unsigned kUartFunc = 1;
// Both rates of the controller's life are checked in loopback before it is powered: 115200 (its start-up rate) and 3.2 Mbaud
// (kaanapali-mtp.dts / kaanapali-oneplus-infiniti-common.dts max-speed; sheng and aston BluetoothProbe.cpp qbt_boot(.., 3200000)).
// The boot asks for 3.2 Mbaud: qbt_boot_variant's peri_baud path is hci_qca.c qca_setup at the SM8850 Linux pin (version read at
// 115200, qca_peri_set_baudrate, qca_set_speed(QCA_OPER_SPEED), then the download at the operating rate; apfs-112's 299 KB
// rampatch took 28 s at 115200). A failed 3.2 Mbaud boot is retried once at 115200 after a power cycle (restart()), as
// qca_setup retries after qca_power_off; apfs-112 booted at 115200.
constexpr uint32_t kInitBaud = 115200, kOperBaud = 3200000;
constexpr unsigned kStartDelayS = 60;   // after the touch thread's RPMh vote (it starts 20 s in)
constexpr unsigned kOversampling = 16;  // qcom_geni_serial.c on QUP >= 2.5 (checked in run())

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
constexpr uint32_t kRfrOff = 0x80000002u;                   // qbt_geni_regs.h G_RFR_OFF: manual RFR, not ready

struct Window {IOMemoryMap *map; volatile uint32_t *va;};
struct Bt {
    Window gcc, se, qup, rsc, db, pin[5];   // pin: 18, 24, 25, 26, 27
    Window spmiCore, spmiMap, spmiOwn, spmiObs, spmiChnl;   // spmiObs/spmiChnl: the page holding BT_EN's channel
    uint32_t spmiObsOff, spmiChnlOff;       // the channel's offset in that page (spmiChnl unmapped unless EE 0 owns BT_EN)
    uint32_t baud, hz, div, rxDepth, txBytes, rxTotal, sErrors, refused;
    bool reading, flow, loopback;
    struct qbt *core;
    uint64_t hostBytes;
    uint8_t rx[256];        // FIFO bytes not yet taken by qbt_receive (or the loopback pattern)
    unsigned rxLength;
    uint16_t hciWant;       // opcode hci() waits for; qReceive keeps its Command Complete/Status in hciEvent (H4 type first)
    uint8_t hciEvent[16];
    unsigned hciLength;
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
uint64_t nowNs() {uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns;}

// TLMM CTL: pull [1:0] (1 down, 3 up), func [5:2], drive [8:6] = mA/2-1, OE [9], EGPIO_PRESENT [11], EGPIO_ENABLE [12]
// (pinctrl-kaanapali.c PINGROUP: mux_bit 2, pull_bit 0, drv_bit 6, oe_bit 9, egpio_present 11, egpio_enable 12).
void gpio(Window &w, unsigned func, unsigned pull, unsigned ma, int out) {
    if (out >= 0) wr(w, 4, out ? 2u : 0u);
    uint32_t ctl = rd(w, 0) & ~0x3ffu;
    ctl |= pull | (func << 2) | ((ma / 2 - 1) << 6) | (out >= 0 ? 0x200u : 0u);
    if (ctl & (1u << 11)) ctl |= 1u << 12;
    wr(w, 0, ctl);
}
// Stage: 0 before anything, 1 after BT_EN high (GPIO 18 = SW_CTRL), 2 with the UART function, 3 after qbt_boot.
const unsigned kPins[5] __attribute__((section("__DATA_CONST,__const"))) = {kSwCtrl, kCts, kRts, kTx, kRx};
void pinsDump(unsigned stage) {
    const unsigned *pins = kPins;
    WUJI_LOG("wuji bt: pins[%u]: %u=%#x/%u %u=%#x/%u %u=%#x/%u %u=%#x/%u %u=%#x/%u\n", stage,
             pins[0], rd(gBt->pin[0], 0), rd(gBt->pin[0], 4) & 3u, pins[1], rd(gBt->pin[1], 0), rd(gBt->pin[1], 4) & 3u,
             pins[2], rd(gBt->pin[2], 0), rd(gBt->pin[2], 4) & 3u, pins[3], rd(gBt->pin[3], 0), rd(gBt->pin[3], 4) & 3u,
             pins[4], rd(gBt->pin[4], 0), rd(gBt->pin[4], 4) & 3u);
}

// ---- clocks: Sm8850Gcc.c vote, SE5's branch, Sm8850GeniUart.c RCG ----

bool branchOn(uint32_t cbcr) {return !(rd(gBt->gcc, cbcr) & 0x80000000u);}
// SE5's branch after the vote (CLK_OFF, bit 31): the first access to GCC page 0x1a8000, on its own so a hang there is named.
int se5Branch() {
    for (unsigned t = 0; t < 10000 && !branchOn(kSe5Cbcr); t++) IODelay(1);
    const uint32_t cbcr = rd(gBt->gcc, kSe5Cbcr);
    WUJI_LOG("wuji bt: SE5 branch %#x = %#x\n", kSe5Cbcr, cbcr);
    return (cbcr & 0x80000000u) ? -1 : 0;
}
int clocks() {
    const Window &g = gBt->gcc;
    const uint32_t before = rd(g, kGccVote);
    if (!sm8850_geni_uart18_vote(g.va + kGccVote / 4, true)) {WUJI_LOG("wuji bt: gcc vote %#x not taken\n", before); return -1;}
    for (uint32_t b : kWrap3Branches) {
        for (unsigned t = 0; t < 10000 && !branchOn(b); t++) IODelay(1);
        if (!branchOn(b)) {WUJI_LOG("wuji bt: wrapper 3 branch %#x off (%#x)\n", b, rd(g, b)); return -1;}
    }
    IODelay(100);   // SE5's own branch (kSe5Cbcr) is polled by se5Branch, after its own next: line
    WUJI_LOG("wuji bt: gcc vote %#x -> %#x\n", before, rd(g, kGccVote));
    return 0;
}
uint32_t gccRead(void *, uint32_t off) {return rd(gBt->gcc, off);}
void gccWrite(void *, uint32_t off, uint32_t v) {wr(gBt->gcc, off, v);}
void delayUs(void *, unsigned us) {IODelay(us);}
// sheng setRate / prepareEngine: the RCG for baud (Sm8850GeniUart.c), then qbt_geni_set_rate's divider in both serial clock
// configurations with SE_GENI_CLK_SEL 0. The engine is stopped (no sequencer active) when this runs.
int setClock(uint32_t baud) {
    // Constant tables with pointers go to __DATA_CONST: the kernel's __DATA (and __TEXT) have no room left.
    static const struct sm8850_geni_clock_io io __attribute__((section("__DATA_CONST,__const"))) = {nullptr, gccRead, gccWrite, delayUs};
    uint32_t hz = 0, div = 0;
    const int e = sm8850_geni_uart18_source(&io, baud, &hz);
    const Window &g = gBt->gcc;
    WUJI_LOG("wuji bt: SE5 RCG %#x for %u baud -> %d: cmd=%#x cfg=%#x m=%#x n=%#x d=%#x dfs=%#x, %u Hz\n", kSe5Rcg, baud, e,
             rd(g, kSe5Rcg), rd(g, kSe5Rcg + 4), rd(g, kSe5Rcg + 8), rd(g, kSe5Rcg + 0xc), rd(g, kSe5Rcg + 0x10),
             rd(g, kSe5Rcg + 0x14), hz);
    if (e) return e;
    if (wuji_bt_clk_div(hz, baud, kOversampling, &div)) {WUJI_LOG("wuji bt: no divider for %u baud from %u Hz\n", baud, hz); return -ERANGE;}
    seW(M_CLK_CFG, (div << 4) | 1u);                          // CLK_DIV_SHFT 4, SER_CLK_EN
    seW(S_CLK_CFG, (div << 4) | 1u);
    seW(CLK_SEL, 0);
    gBt->baud = baud; gBt->hz = hz; gBt->div = div;
    wuji_bt_stats[2] = (int32_t)baud;
    return 0;
}

// ---- GENI UART, FIFO mode (qcom_geni_serial.c, qcom-geni-se.c; RFR/CTS as qbt_geni.c) ----

// Stage: 0 as found, 1 set up, 2 after the controller start-up.
void seDump(unsigned stage) {
    WUJI_LOG("wuji bt: se[%u]: fw=%#x if_disable=%#x status=%#x hw0=%#x hw1=%#x clk_sel=%#x m_clk=%#x dma=%#x m_irq=%#x "
             "s_irq=%#x tx=%#x rx=%#x ios=%#x io_macro=%#x loop=%#x rfr=%#x tx_cfg=%#x\n", stage, se(FW_REVISION), se(IF_DISABLE),
             se(GENI_STATUS), se(HW_PARAM_0), se(HW_PARAM_1), se(CLK_SEL), se(M_CLK_CFG), se(DMA_MODE_EN), se(M_IRQ_STATUS),
             se(S_IRQ_STATUS), se(TX_FIFO_STATUS), se(RX_FIFO_STATUS), se(GENI_IOS), se(IO_MACRO_CTRL), se(LOOPBACK_CFG),
             se(MANUAL_RFR), se(TX_TRANS_CFG));
}
bool waitSet(uint32_t reg, uint32_t mask, unsigned us) {
    for (unsigned i = 0; i < us; i++) {if (se(reg) & mask) return true; IODelay(1);}
    return (se(reg) & mask) != 0;
}
// qbt_geni.c rfr(): RTS follows the hardware watermark only while RX runs with flow control on; otherwise manual, not ready.
void rfr() {seW(MANUAL_RFR, gBt->reading && gBt->flow ? 0u : kRfrOff);}
// sheng stopEngine without the DMA resets: cancel, then abort, whatever command either sequencer still runs.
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
    gBt->reading = false;
    rfr();
    return (se(GENI_STATUS) & (M_ACTIVE | S_ACTIVE)) ? -1 : 0;
}
// qcom_geni_serial_port_setup + geni_se_init + geni_se_select_fifo_mode + qcom_geni_serial_set_termios (8N1). Flow control on,
// as qbt_geni_prepare: CTS honoured (UART_CTS_MASK clear) and RFR not ready until RX starts. SE_IRQ_EN stays 0: nothing is
// attached to SPI 587, the status registers are polled. The clock is setClock's.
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
    // FIFO depths: geni_se_get_rx/tx_fifo_depth, SE_HW_PARAM_1/0 bits 21:16, 23:16 from QUP_SE_VERSION_3_10 (0x300a0000).
    const uint32_t ver = rd(gBt->qup, 4), mask = ver >= 0x300a0000u ? 0xffu : 0x3fu;
    gBt->rxDepth = (se(HW_PARAM_1) >> 16) & mask;
    if (gBt->rxDepth < 4) gBt->rxDepth = 16;                  // DEF_FIFO_DEPTH_WORDS
    uint32_t txDepth = (se(HW_PARAM_0) >> 16) & mask;
    if (txDepth < 4) txDepth = 16;
    gBt->txBytes = 4 * (txDepth - 1);                         // one UART_START_TX never outgrows the FIFO: no wait inside a write
    seW(RX_WATERMARK, 2);                                     // UART_RX_WM
    seW(RX_RFR_WATERMARK, gBt->rxDepth - 2);
    seW(M_IRQ_EN, se(M_IRQ_EN) | kMIrqEn);
    seW(S_IRQ_EN, se(S_IRQ_EN) | kSIrqEn);
    seW(RX_STALE_CNT, 10u * 16u);                             // DEFAULT_BITS_PER_CHAR * STALE_TIMEOUT
    seW(LOOPBACK_CFG, 0);
    // set_termios: no parity (UART_TX_PAR_EN bit 0, UART_RX_PAR_EN bit 3, PAR_CALC_EN bit 0), CTS honoured (UART_CTS_MASK bit 1
    // clear: hci_qca opens the port with CRTSCTS), 8 bits, one stop bit.
    gBt->flow = true;
    seW(TX_TRANS_CFG, se(TX_TRANS_CFG) & ~3u);
    seW(TX_PARITY_CFG, se(TX_PARITY_CFG) & ~1u);
    seW(RX_TRANS_CFG, se(RX_TRANS_CFG) & ~(1u << 3));
    seW(RX_PARITY_CFG, se(RX_PARITY_CFG) & ~1u);
    seW(TX_WORD_LEN, 8); seW(RX_WORD_LEN, 8); seW(TX_STOP_BIT_LEN, 0);
    rfr();
    seW(M_IRQ_CLEAR, ~0u); seW(S_IRQ_CLEAR, ~0u);
    return 0;
}
// qcom_geni_serial_start_rx_fifo: UART_START_READ on the secondary sequencer, parameter 0; then RTS to the watermark.
void rxStart() {seW(S_IRQ_CLEAR, ~0u); seW(S_CMD0, 1u << 27); gBt->reading = true; rfr();}
// qcom_geni_serial_stop_rx_fifo: RTS off, cancel, then abort if it is still active.
void rxStop() {
    gBt->reading = false; rfr();
    if (!(se(GENI_STATUS) & S_ACTIVE)) return;
    seW(S_CMD_CTRL, 1u << 2);
    if (!waitSet(S_IRQ_STATUS, S_CMD_CANCEL, 5000) || (se(GENI_STATUS) & S_ACTIVE)) {
        seW(S_CMD_CTRL, 1u << 1); (void)waitSet(S_IRQ_STATUS, S_CMD_ABORT, 5000);
    }
    seW(S_IRQ_CLEAR, ~0u);
}
// qcom_geni_serial_handle_rx_fifo: whole words, the last one partial when RX_LAST (bit 31) gives its byte count (bits 30:28).
// Bytes go to gBt->rx while it has room; the FIFO keeps the rest, and RFR holds the controller once it reaches the watermark.
unsigned rxPoll() {
    Bt &b = *gBt;
    unsigned got = 0;
    for (;;) {
        const uint32_t st = se(RX_FIFO_STATUS), wc = st & 0x1ffffffu;
        if (!wc || sizeof(b.rx) - b.rxLength < 4) break;
        const uint32_t w = se(RX_FIFO);
        unsigned n = 4;
        if (wc == 1 && (st & 0x80000000u) && ((st >> 28) & 7u)) n = (st >> 28) & 7u;
        for (unsigned j = 0; j < n; j++, got++) b.rx[b.rxLength++] = (uint8_t)(w >> (8 * j));
    }
    const uint32_t s = se(S_IRQ_STATUS);
    if (s & kSRxErrors) {b.sErrors |= s & kSRxErrors; seW(S_IRQ_CLEAR, s & kSRxErrors);}
    if (s & ((1u << 26) | (1u << 27))) seW(S_IRQ_CLEAR, s & ((1u << 26) | (1u << 27)));
    b.rxTotal += got;
    wuji_bt_stats[4] = (int32_t)b.rxTotal;
    return got;
}
// qbt_geni_drained: no main sequencer command and an empty TX FIFO.
bool txDrained() {return !(se(GENI_STATUS) & M_ACTIVE) && !se(TX_FIFO_STATUS);}
// qcom_geni_serial_setup_tx + the FIFO fill: SE_UART_TX_TRANS_LEN, UART_START_TX on the main sequencer, words least significant
// byte first. At most txBytes, so the FIFO takes them at once; 0 while the previous write is still on the wire.
size_t txStart(const uint8_t *p, size_t n) {
    if (!n || !txDrained()) return 0;
    if (n > gBt->txBytes) n = gBt->txBytes;
    seW(M_IRQ_CLEAR, ~0u);
    seW(TX_TRANS_LEN, (uint32_t)n);
    seW(M_CMD0, 1u << 27);
    for (size_t put = 0; put < n;) {
        uint32_t w = 0;
        for (unsigned j = 0; j < 4 && put < n; j++, put++) w |= (uint32_t)p[put] << (8 * j);
        seW(TX_FIFO, w);
    }
    return n;
}
// Waits for the wire to drain; false (and the command cancelled) when it does not within ms.
bool txWait(unsigned ms) {
    const uint64_t end = nowNs() + 1000000ull * ms;
    while (!txDrained()) {
        if (nowNs() >= end) {
            WUJI_LOG("wuji bt: TX not done: status %#x m_irq %#x tx %#x ios %#x\n", se(GENI_STATUS), se(M_IRQ_STATUS),
                     se(TX_FIFO_STATUS), se(GENI_IOS));
            seW(M_CMD_CTRL, 1u << 2);
            if (!waitSet(M_IRQ_STATUS, M_CMD_CANCEL, 2000)) {seW(M_CMD_CTRL, 1u << 1); (void)waitSet(M_IRQ_STATUS, M_CMD_ABORT, 2000);}
            seW(M_IRQ_CLEAR, ~0u);
            return false;
        }
        IODelay(10);
    }
    seW(M_IRQ_CLEAR, ~0u);
    return true;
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

// sheng loopbackCheck: GENI's internal loopback (TX to RX and RFR to CTS) before any pin is a UART pin, so the clock, FIFO,
// packing and sequencer commands are checked without the controller; here at each rate the controller will use.
int loopback(uint32_t baud) {
    static const uint8_t pattern[16] __attribute__((section("__DATA_CONST,__const"))) =
        {0x01, 0x55, 0xaa, 0x00, 0xff, 0x04, 0x0e, 0x7e, 0x81, 0x42, 0x24, 0x18, 0x10, 0x20, 0x40, 0x80};
    Bt &b = *gBt;
    if (stopEngine() || setClock(baud)) return -1;
    seW(LOOPBACK_CFG, 3);
    b.rxLength = 0;
    rxStart();
    const size_t sent = txStart(pattern, sizeof(pattern));
    const bool drained = sent == sizeof(pattern) && txWait(50);
    const uint64_t end = nowNs() + 50000000ull;
    while (drained && b.rxLength < sizeof(pattern) && nowNs() < end) {if (!rxPoll()) IODelay(100);}
    const bool match = b.rxLength == sizeof(pattern) && !memcmp(b.rx, pattern, sizeof(pattern));
    WUJI_LOG("wuji bt: loopback at %u baud (%u Hz / %u / %u): sent %u, %u of %u bytes back, match %d, s_errors %#x\n", baud,
             b.hz, b.div, kOversampling, (unsigned)sent, b.rxLength, (unsigned)sizeof(pattern), match, b.sErrors);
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

// ---- QcaBluetooth platform (qbt.h struct qbt_platform; sheng BluetoothProbe.cpp worker() callbacks, polled) ----

void *qAllocate(void *, size_t n) {return IOMallocData(n);}
void qRelease(void *, void *p, size_t n) {IOFreeData(p, n);}
uint64_t qNow(void *) {return nowNs();}
// A refused write is retried by qbt at QBT_TX_POLL (1 ms) while the UART is idle; a busy UART returns 0 too.
size_t qWrite(void *, const uint8_t *p, size_t n) {
    if (!gBt->reading) {gBt->refused++; return 0;}
    return txStart(p, n);
}
bool qDrained(void *) {return txDrained();}
// sheng setRate: quiesce (RX stopped, TX drained: qbt calls this after qbt_drain), the RCG and divider, RX again.
int qSpeed(void *, uint32_t baud) {
    if (!txWait(50)) return -EBUSY;
    rxStop();
    const int e = setClock(baud);
    rxStart();
    WUJI_LOG("wuji bt: UART speed %u -> %d\n", baud, e);
    return e;
}
// qbt_geni_set_flow: CTS honoured or ignored (UART_CTS_MASK), RTS to the watermark or held not ready.
int qFlow(void *, bool enabled) {
    gBt->flow = enabled;
    const uint32_t cfg = se(TX_TRANS_CFG);
    seW(TX_TRANS_CFG, enabled ? (cfg & ~2u) : (cfg | 2u));
    rfr();
    return 0;
}
// qbt.h: clock(false) succeeds only with a real RX wake source armed. None is (no TLMM 27 wake interrupt in polled mode), so the
// clock stays on and qbt never gates it.
int qClock(void *, bool enabled) {return enabled ? 0 : -ENOTSUP;}
void qPump(void *) {
    Bt &b = *gBt;
    (void)rxPoll();
    if (!b.rxLength || !b.core) return;
    size_t used = qbt_receive(b.core, b.rx, b.rxLength);
    if (used > b.rxLength) used = b.rxLength;
    memmove(b.rx, b.rx + used, b.rxLength - used);
    b.rxLength -= (unsigned)used;
}
// No interrupt wakes this thread: it polls at most 1 ms apart (the RX FIFO holds 192 bytes, 16 ms at 115200; RFR holds the
// controller beyond that). A TX chunk on the wire stands in for qbt_geni's TX-done interrupt: the wait ends after its wire time
// (the FIFO words + the shift register, 10 bits a byte), so at 3.2 Mbaud a 188-byte chunk costs 0.6 ms rather than a 1 ms tick.
void qWait(void *, uint64_t deadline) {
    const uint64_t t = nowNs();
    if (deadline <= t) return;
    uint64_t left = deadline - t;
    if (gBt->baud && !txDrained()) {
        const uint64_t wire = ((se(TX_FIFO_STATUS) & 0xfffffffu) + 1) * 40ull * 1000000000ull / gBt->baud;
        if (wire < left) left = wire;
    }
    if (left >= 1000000ull) IOSleep(1);
    else IODelay((uint32_t)(left / 1000) + 1);
}
// Host side: no UART.SK transport in this milestone (qbt_transport.c comes with bluetoothd); packets after start-up are counted,
// and the event hci() waits for is kept. qbt delivers an event whole: 04, then Command Complete (0e len ncmd opcode status ..)
// or Command Status (0f len status ncmd opcode).
size_t qReceive(void *, const uint8_t *p, size_t n) {
    Bt &b = *gBt;
    b.hostBytes += n;
    if (b.hciWant && n >= 7 && p[0] == 4 &&
        ((p[1] == 0x0e && (p[4] | p[5] << 8) == b.hciWant) || (p[1] == 0x0f && (p[5] | p[6] << 8) == b.hciWant))) {
        b.hciLength = n < sizeof(b.hciEvent) ? (unsigned)n : (unsigned)sizeof(b.hciEvent);
        memcpy(b.hciEvent, p, b.hciLength);
        b.hciWant = 0;
    }
    return n;
}
int qFirmware(void *, const char *name, const uint8_t **data, size_t *size) {
    uint8_t *bytes = nullptr;
    const int e = wuji_qcabt_firmware_read(name, &bytes, size);
    *data = bytes;
    WUJI_LOG("wuji bt: firmware %s -> %d (%lu bytes)\n", name, e, (unsigned long)(e ? 0 : *size));
    return -e;
}
void qFirmwarePut(void *, const uint8_t *data, size_t size) {wuji_qcabt_firmware_release(const_cast<uint8_t *>(data), size);}
void qLog(void *, int level, const char *line) {WUJI_LOG("wuji bt: qca<%d> %s\n", level, line);}

// sheng address(): the BD address from /chosen unique-chip-id (WujiBtCore.c). Publishing it (local-mac-address, the bluetooth
// IOService) needs the bluetooth DT node, which wuji does not have yet.
bool address(uint8_t out[6]) {
    static const char kChosen[] __attribute__((section("__DATA_CONST,__const"))) = "/chosen";
    static const char kChipId[] __attribute__((section("__DATA_CONST,__const"))) = "unique-chip-id";
    IORegistryEntry *chosen = IORegistryEntry::fromPath(kChosen, gIODTPlane);
    OSData *id = chosen ? OSDynamicCast(OSData, chosen->getProperty(kChipId)) : nullptr;
    const bool ok = id && id->getLength() >= 8 &&
        !wuji_bt_address(static_cast<const uint8_t *>(id->getBytesNoCopy()), id->getLength(), out);
    if (chosen) chosen->release();
    return ok;
}

// ---- controller ----

// sheng powerOn: UART pins as GPIOs with Android's default pulls (CTS none, RTS down, TX up, RX down) while BT_EN moves, then the
// qup3_se5 function with the active pulls (RX none).
void pinsGpio() {
    gpio(gBt->pin[1], 0, 0, 2, -1); gpio(gBt->pin[2], 0, 1, 2, -1); gpio(gBt->pin[3], 0, 3, 2, -1); gpio(gBt->pin[4], 0, 1, 2, -1);
}
void pinsUart() {
    gpio(gBt->pin[1], kUartFunc, 0, 2, -1); gpio(gBt->pin[2], kUartFunc, 1, 2, -1); gpio(gBt->pin[3], kUartFunc, 3, 2, -1);
    gpio(gBt->pin[4], kUartFunc, 0, 2, -1);
}
// hci_qca.c qca_setup's retry (qca_power_off, the port reopened at the init speed, qca_power_on): engine stopped, pins as GPIOs,
// BT_EN low 100 ms, the host back at 115200 with flow control, BT_EN high, settle, UART function, RX on. Every region is mapped.
int restart() {
    Bt &b = *gBt;
    if (stopEngine()) return -EIO;
    b.rxLength = 0;
    pinsGpio();
    if (btEnable(false)) return -EIO;
    IOSleep(100);
    if (setClock(kInitBaud) || qFlow(nullptr, true) || btEnable(true)) return -EIO;
    IOSleep(100);
    pinsUart();
    rxStart();
    IOSleep(20);
    (void)rxPoll();
    b.rxLength = 0;
    return 0;
}
int boot(uint32_t baud, const uint8_t bd[6]) {
    Bt &b = *gBt;
    // Peach / BRAHMA: the SM8850 Linux pin's firmware-name (Xlie 0eca928 kaanapali-oneplus-infiniti-common.dts) with the TLV
    // rampatch, and its peripheral baud handshake (patches/QcaBluetooth/0001).
    static const char kRampatch[] __attribute__((section("__DATA_CONST,__const"))) = "brhbtfw20.tlv";
    static const char kNvm[] __attribute__((section("__DATA_CONST,__const"))) = "brhbtnv20";
    static const struct qbt_variant peach __attribute__((section("__DATA_CONST,__const"))) = {kRampatch, kNvm, true};
    wuji_bt_stats[5] = 1;
    const uint64_t start = nowNs();
    const int e = qbt_boot_variant(b.core, baud, bd, &peach);
    const uint64_t ms = (nowNs() - start) / 1000000ull;
    struct qbt_info info;
    struct qbt_stats stats;
    qbt_get_info(b.core, &info);
    qbt_get_stats(b.core, &stats);
    wuji_bt_stats[5] = e; wuji_bt_stats[6] = (int32_t)info.soc; wuji_bt_stats[7] = (int32_t)info.product;
    WUJI_LOG("wuji bt: qbt_boot %u baud -> %d in %llu ms: state %u product %#x soc %#x rom %#x patch %#x firmware '%s' baud %u\n",
             baud, e, ms, info.state, info.product, info.soc, info.rom, info.patch, info.firmware, info.baud);
    WUJI_LOG("wuji bt: qbt stats: tx %llu rx %llu commands %llu timeouts %llu malformed %llu unmatched %llu tlv %llu/%llu final %#llx "
             "hw errors %llu (last %#llx); refused writes %u, s_errors %#x\n", stats.tx_bytes, stats.rx_bytes, stats.commands,
             stats.timeouts, stats.malformed, stats.unmatched_events, stats.tlv_acks, stats.tlv_sent, stats.tlv_final_status,
             stats.hardware_errors, stats.last_hardware_error, b.refused, b.sErrors);
    return e;
}
// One HCI command through qbt's host path (qbt_set_service, qbt_transmit, qbt_step; the reply reaches qReceive), the way the
// UART.SK transport will send bluetoothd's: qbt wakes the controller first when IBS is armed (3.2 Mbaud). 0 with a Command
// Complete of status 0 in hciEvent and at least need bytes; 2 s at most.
int hci(uint16_t op, unsigned need) {
    Bt &b = *gBt;
    const uint8_t cmd[4] = {1, (uint8_t)op, (uint8_t)(op >> 8), 0};
    b.hciLength = 0; b.hciWant = op;
    int e = qbt_transmit(b.core, cmd, sizeof(cmd));
    const uint64_t end = nowNs() + 2000000000ull;
    while (!e && b.hciWant) {
        qPump(nullptr);
        qbt_step(b.core);
        struct qbt_info info;
        qbt_get_info(b.core, &info);
        const uint64_t t = nowNs();
        if (info.state == 3) e = info.error ? info.error : -EIO;
        else if (b.hciWant && t >= end) e = -ETIMEDOUT;
        else if (b.hciWant) {
            uint64_t next = qbt_deadline(b.core);
            if (!next || next > t + 1000000ull) next = t + 1000000ull;   // qbt run(): QBT_TX_POLL while bytes wait
            qWait(nullptr, next);
        }
    }
    b.hciWant = 0;
    if (!e && (b.hciEvent[1] != 0x0e || b.hciEvent[6])) e = -EIO;   // Command Status, or a nonzero status
    if (!e && b.hciLength < need) e = -EMSGSIZE;
    if (e) WUJI_LOG("wuji bt: HCI %#06x -> %d (event %u bytes: %02x %02x .. status %02x)\n", op, e, b.hciLength, b.hciEvent[1],
                    b.hciEvent[2], b.hciEvent[1] == 0x0f ? b.hciEvent[3] : b.hciEvent[6]);
    return e;
}
// Linux hci_core's first reads after the vendor setup (hci_init1: Read Local Version Information, Read BD_ADDR). BD_ADDR comes
// back little-endian; it should be the address qca_set_bdaddr wrote.
int hciReads(const uint8_t bd[6]) {
    Bt &b = *gBt;
    qbt_set_service(b.core, true);
    int e = hci(0x1001, 15);
    const uint8_t *r = b.hciEvent + 7;
    if (!e)
        WUJI_LOG("wuji bt: HCI local version: hci %u revision %#x lmp %u subversion %#x manufacturer %#x\n", r[0], r[1] | r[2] << 8,
                 r[3], r[6] | r[7] << 8, r[4] | r[5] << 8);
    int e2 = hci(0x1009, 13);
    if (!e2) {
        bool match = true;
        for (unsigned i = 0; i < 6; i++) match &= r[5 - i] == bd[i];
        WUJI_LOG("wuji bt: HCI BD_ADDR %02x:%02x:%02x:%02x:%02x:%02x, matches the address set %d\n", r[5], r[4], r[3], r[2], r[1], r[0],
                 match);
        if (!match) e2 = -EIO;
    }
    qbt_set_service(b.core, false);
    struct qbt_stats stats;
    qbt_get_stats(b.core, &stats);
    WUJI_LOG("wuji bt: HCI reads -> %d/%d (wake ind %llu, wake ack %llu, sleep ind %llu, wake retries %llu, malformed %llu)\n", e, e2,
             stats.wake_ind, stats.wake_ack, stats.sleep_ind, stats.wake_retries, stats.malformed);
    return e ? e : e2;
}

int controller() {
    Bt &b = *gBt;
    uint8_t bd[6];
    if (!address(bd)) {WUJI_LOG("wuji bt: no /chosen unique-chip-id: no BD address\n"); return -ENOENT;}
    WUJI_LOG("wuji bt: BD address %02x:%02x:%02x:%02x:%02x:%02x\n", bd[0], bd[1], bd[2], bd[3], bd[4], bd[5]);
    static const struct qbt_platform ops __attribute__((section("__DATA_CONST,__const"))) = {nullptr, qAllocate, qRelease, qNow, qWrite, qDrained, qSpeed, qFlow, qClock, qPump, qWait,
                                                                                     qReceive, qFirmware, qFirmwarePut, qLog, nullptr};
    b.core = qbt_create(&ops);
    if (!b.core) return -ENOMEM;
    // The firmware is read during qca_uart_setup; the Data addon is normally mounted long before this thread gets here.
    if (wuji_qcabt_firmware_wait(30)) WUJI_LOG("wuji bt: Data addon not mounted: the firmware reads will fail (EAGAIN)\n");
    int e = boot(kOperBaud, bd);
    if (e) {
        WUJI_LOG("wuji bt: %u baud boot failed (%d): power cycle, then %u baud\n", kOperBaud, e, kInitBaud);
        const int r = restart();
        if (r) {WUJI_LOG("wuji bt: restart -> %d\n", r); return e;}
        e = boot(kInitBaud, bd);
    }
    if (e) return e;
    wuji_bt_stats[0] = 10;
    return hciReads(bd);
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
    // sheng: QUP >= 2.5 (oversampling 16) and the UART protocol (2) loaded in the SE; FIFO mode needs the FIFO interface.
    if (qupVersion < 0x20050000u || ((fw >> 8) & 0xffu) != 2 || (se(IF_DISABLE) & 1u)) return fail(3);
    wuji_bt_stats[0] = 4;
    NEXT("GCC page 0x1a8000, SE5 branch (read)", kGcc + kSe5Cbcr);
    if (se5Branch()) return fail(4);
    if (stopEngine()) {WUJI_LOG("wuji bt: SE5 sequencers did not stop (status %#x)\n", se(GENI_STATUS)); return fail(4);}
    NEXT("SE5 RCG writes (DFS off, M/N/D, GPLL0 even, update)", kGcc + kSe5Rcg);
    if (setClock(kInitBaud)) return fail(4);
    NEXT("SE5 FIFO-mode set-up (writes)", kSe);
    if (seSetup()) return fail(5);
    seDump(1);
    wuji_bt_stats[0] = 5;
    if (loopback(kOperBaud) || loopback(kInitBaud)) return fail(6);   // ends at the start-up rate
    wuji_bt_stats[0] = 6;
    // BT_EN reachable before anything is powered: its bus 1 APID, EE 0 ownership, an LV/MV PMIC GPIO (reads only). A failure here
    // leaves every rail and pin as found.
    if (const int e = spmiSetup()) {WUJI_LOG("wuji bt: SPMI bus 1 set-up for BT_EN -> %d\n", e); return fail(7);}
    if (const int e = btEnDump(0)) {WUJI_LOG("wuji bt: BT_EN not readable or not an LV/MV PMIC GPIO (%d); not written\n", e); return fail(7);}
    if (!b.spmiChnl.va) {WUJI_LOG("wuji bt: BT_EN is not EE 0's to write; nothing powered\n"); return fail(7);}
    // Power. The touch thread votes through the same DRV's TCSs once, about 20 s after its start; this thread starts 60 s in
    // (kStartDelayS), so the two never pick a TCS at the same time unless wuji-touch-delay moves the touch past 60 s. Wi-Fi
    // (WujiWifi.c) votes the same rails under its own mutex: wuji_bt_start refuses to run with it (see there).
    const int votes = rpmhVotes();
    WUJI_LOG("wuji bt: supply and clock votes -> %d\n", votes);
    if (votes) return fail(7);
    wuji_bt_stats[0] = 7;
    // sheng powerOn: UART pins as GPIOs with Android's default pulls, BT_EN low 100 ms, high, settle, then the UART function with
    // the active pulls.
    NEXT("UART pins as GPIOs", kTlmm + 0x1000ull * kCts);
    pinsGpio();
    NEXT("BT_EN low (SPMI writes)", kBtEnPpid);
    if (btEnable(false)) return fail(8);
    IOSleep(100);
    NEXT("BT_EN high (SPMI write)", kBtEnPpid);
    if (btEnable(true)) return fail(8);
    (void)btEnDump(1);
    IOSleep(100);
    wuji_bt_stats[0] = 8;
    pinsDump(1);   // GPIO 18 (SW_CTRL) input high once the controller is up
    NEXT("UART pins to qup3_se5 (function 1)", kTlmm + 0x1000ull * kCts);
    pinsUart();
    pinsDump(2);
    rxStart();
    IOSleep(20);
    (void)rxPoll();
    if (b.rxLength) HEXLOG("before the first command", b.rx, b.rxLength);   // sheng log-bluetooth=2: controller output, not a reply
    b.rxLength = 0;
    wuji_bt_stats[0] = 9;
    const int err = controller();
    seDump(2);
    pinsDump(3);
    rxStop();
    WUJI_LOG("wuji bt: milestone 3 -> %d at %u baud (rx %u bytes, host %llu bytes, s_errors %#x); controller left powered\n", err,
             b.baud, b.rxTotal, b.hostBytes, b.sErrors);
    if (err) return wuji_bt_stats[0] == 10 ? fail(10) : fail(9);
    wuji_bt_stats[0] = 11;
    return 0;
}

void btThread(void *, wait_result_t) {
    IOSleep(kStartDelayS * 1000);
    gBt = static_cast<Bt *>(IOMallocZeroData(sizeof(Bt)));
    if (!gBt) {(void)fail(1); return;}
    (void)run();
    // Windows stay mapped (boot lifetime), as TouchProbe's; the controller stays on for the next milestone's transport.
}
}

extern "C" void wuji_bt_start(void) {
    uint32_t features = 0;
    static const char kArg[] __attribute__((section("__DATA_CONST,__const"))) = "wuji-f";
    if (!PE_parse_boot_argn(kArg, &features, sizeof features) || !(features & WUJI_F_BLUETOOTH)) return;
    // WujiWifi.c (wuji-f 0x2; its sub-bits 0x10000/0x20000 do nothing without it) votes the same WCN rails (S2J/S1J/S7F/S8F/
    // L3G/L2G) and RF clock on apps DRV 2 under its own mutex: one radio per boot until a shared WCN power owner exists (sheng
    // WcnPower.h: one vote per radio, the last owner releases; WCN on active TCS 0 only).
    if (features & 0x2u) {
        WUJI_LOG("wuji bt: wuji-f %#x also starts Wi-Fi; Bluetooth not started (no shared WCN power owner yet)\n", features);
        wuji_bt_stats[0] = -1;
        return;
    }
    uint32_t expected = 0;
    if (!__atomic_compare_exchange_n(&gStarted, &expected, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    thread_t thread = nullptr;
    if (kernel_thread_start(btThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else (void)fail(1);
}
