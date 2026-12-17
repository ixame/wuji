// SPDX-License-Identifier: BSD-2-Clause-Patent
// wuji main screen touch, step 1 (boot argument wuji-touch=1): the SPI controller's state, read before anything drives it.
// The touch IC is a Goodix GT9976N (Android: gt9976n_thp_driver on spi19.0) on QUPv3 wrapper 4 SE0 (0x01a80000), the same
// serial engine data-a-live's pandora (Xiaomi 17 Pro, SM8850) drives its Synaptics touch on; this follows pandora's
// wsl/pandora_touch.c (pt_clocks, pt_clock_dump, pt_se_dump, pt_pins_dump, pt_smmu_setup's lookup) with wuji's pins:
//   SPI GPIO 48 MISO, 49 MOSI, 50 CLK, 51 CS (qup4_se0, function 1); IRQ GPIO 158; reset GPIO 7.
// GCC offsets from gcc-kaanapali.c as pandora: wrapper 4 vote 0x52018 bits 22-26, SE0 RCG 0xa9014. TLMM pins 0x1000 apart from
// 0x0f100000 (0x0f0xxxxx hangs the bus). The only stores: the wrapper 4 clock vote and, without DFS, the SE0 RCG set to XO/1,
// as pandora's probe bit does. The rest reads, so the log says whether SE0 has its FIFO (pandora's does not: GPI DMA only), which
// SMMU stream matches the GPI (0x536) and QUP (0x523) already have, and what the pins are set to. apfs-33: fw 0x102 (SPI),
// IF_DISABLE 1 (no FIFO: GPI DMA only, as on pandora), DFS level 0 = XO, UFS stream 0x60 on SMR 0 / S2CR 0 (a translating
// context), no match yet for 0x536 or 0x523.
// Step 2 (wuji-touch=2): pandora's GPI DMA transport (pt_se_init, pt_smmu_setup, pt_gpi_init, pt_tre, pt_gpi_wait, pt_spi) and
// RPMh vote (pt_rpmh_vote), then the GT9976N bring-up of Android's gt9976n_thp (captures/android-touch/GT9976N_PROTOCOL.md):
// iovdd on, avdd checked, reset, the AA x5 handshake at 0x10000, the version block at 0x10014 and the IC-info block at 0x10070
// (which holds the command and frame addresses the Android HAL passes in). Android's devicetree for wuji (spi19.0 touch@0):
//   iovdd-supply = rpmh-regulator-l4b-e0 ("L4B_E0", 1.8 V, apps RSC DRV 2 0x18920000, tcs-offset 0xd00, distance 0x2a0; cmd-db at
//   0x81c60000: pandora's addresses); avdd = pinctrl "active" touch_avdd_active: PMH0110 (SID 8) GPIO 8, output high;
//   goodix,power-on-delay-us 100000; reset GPIO 7, irq GPIO 158 (flags 2: falling); spi-mode 0, 30 MHz; GPI qcom,gpi-dma@1a00000
//   (gpi-ee-offset 0x10000, gpii-mask 0x1e, static 0x1, stream 0x536); QUP 4 stream 0x523. All of these equal pandora's.
// Differences from pandora: wuji's UFS context translates (pandora's does not), so the DMA page is mapped one to one into it
// (patch 0055, as wuji-ufs-dma=3 maps UFS data); the page is uncached, so pandora's cache maintenance drops out.
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <libkern/OSByteOrder.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include "WujiLog.h"
#include <sys/errno.h>
#include "Sm8850Platform/Sm8850Rpmh.h"
#include "AppsSmmuLock.h"
extern "C" {
#include "WujiTouchCore.h"
}

extern "C" {
volatile int32_t wuji_touch_stats[8];   // [0] step (negative: failed), [1] SE fw, [2] IF_DISABLE, [3] DFS level, [4] detect tries
int wuji_smmu_identity_map(uint64_t pa, uint64_t len, char *why, size_t why_size);   // bsd/dev/wuji_ufs.c (patch 0055)
int wuji_spmi_read8(uint32_t ppid, uint8_t reg, uint8_t *value);                     // ButtonProbe.cpp
int wuji_spmi_write8(uint32_t ppid, uint8_t reg, uint8_t value);                     // ButtonProbe.cpp
void flush_dcache64(addr64_t addr, unsigned count, int phys);                         // osfmk/arm64/caches_asm.s
}

namespace {
constexpr uint64_t kGcc = 0x00100000, kSe = 0x01a80000, kTlmm = 0x0f100000, kSmmu = 0x15000000;
constexpr uint32_t kGccVote = 0x52018, kGccVoteBits = 0x1fu << 22;
constexpr uint32_t kMAhb = 0x23548, kSAhb = 0x2354c, kCore = 0x23550, kCore2x = 0x23564, kS0 = 0xa9004, kS0Rcg = 0xa9014;
constexpr unsigned kIrq = 158, kReset = 7;

struct Window {IOMemoryMap *map; volatile uint32_t *va;};
Window gGcc, gSe, gSmmu;
Window gPin[8];
const unsigned kPins[8] = {48, 49, 50, 51, kReset, kIrq, 0, 0};
constexpr unsigned kPinCount = 6;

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
// Before the first access to each register region, as pandora's pt_step: a bus hang leaves the name as the last line.
void next(const char *what, uint64_t pa) {IOLog("wuji touch: next: first access to %s at %#llx\n", what, pa); IOSleep(50);}
void fail(int step) {wuji_touch_stats[0] = -step; IOLog("wuji touch: step %d failed\n", step);}

bool on(uint32_t cbcr) {return !(rd(gGcc, cbcr) & 0x80000000u);}
void clockDump(const char *when) {
    const uint32_t r = kS0Rcg;
    IOLog("wuji touch: gcc %s: vote=%#x m_ahb=%#x s_ahb=%#x core=%#x core2x=%#x s0=%#x rcg=%#x cfg=%#x dfs=%#x "
          "perf0..3=%#x %#x %#x %#x\n", when, rd(gGcc, kGccVote), rd(gGcc, kMAhb), rd(gGcc, kSAhb), rd(gGcc, kCore),
          rd(gGcc, kCore2x), rd(gGcc, kS0), rd(gGcc, r), rd(gGcc, r + 4), rd(gGcc, r + 0x14), rd(gGcc, r + 0x1c),
          rd(gGcc, r + 0x20), rd(gGcc, r + 0x24), rd(gGcc, r + 0x28));
}
// pandora pt_clocks: vote wrapper 4's clocks on, wait for the branches, then SE0's source at XO (a DFS level, or the RCG).
int clocks() {
    wr(gGcc, kGccVote, rd(gGcc, kGccVote) | kGccVoteBits);
    const uint32_t branches[] = {kMAhb, kSAhb, kCore, kCore2x};
    for (uint32_t b : branches) {
        for (unsigned t = 0; t < 10000 && !on(b); t++) IODelay(1);
        if (!on(b)) {clockDump("branch off"); return -1;}
    }
    const uint32_t r = kS0Rcg;
    unsigned level = 0;
    if (rd(gGcc, r + 0x14) & 1u) {
        while (level < 8 && (rd(gGcc, r + 0x1c + 4 * level) & 0x371fu) != 1u) level++;
        if (level == 8) {clockDump("no XO DFS level"); return -2;}
    } else {
        wr(gGcc, r + 4, (rd(gGcc, r + 4) & ~(0x371fu | (1u << 20))) | 1u);
        wr(gGcc, r, rd(gGcc, r) | 1u);
        unsigned t = 0;
        while (t < 5000 && (rd(gGcc, r) & 1u)) {IODelay(1); t++;}
        if (rd(gGcc, r) & 1u) {clockDump("RCG update timeout"); return -3;}
    }
    wuji_touch_stats[3] = (int32_t)level;
    return 0;
}
void seDump(const char *when) {
    IOLog("wuji touch: se %s: fw=%#x if_disable=%#x status=%#x hw0=%#x hw1=%#x clk_sel=%#x m_clk=%#x dma=%#x gsi_ev=%#x "
          "irq_en=%#x m_irq=%#x m_irq_en=%#x word=%#x tx=%#x rx=%#x\n", when, rd(gSe, 0x68), rd(gSe, 0x64), rd(gSe, 0x40),
          rd(gSe, 0xe24), rd(gSe, 0xe28), rd(gSe, 0x7c), rd(gSe, 0x48), rd(gSe, 0x258), rd(gSe, 0xe18), rd(gSe, 0xe1c),
          rd(gSe, 0x610), rd(gSe, 0x614), rd(gSe, 0x268), rd(gSe, 0x800), rd(gSe, 0x804));
}
void pinsDump(const char *when) {
    char line[256]; int used = 0;
    for (unsigned i = 0; i < kPinCount && used < (int)sizeof(line) - 32; i++)
        used += snprintf(line + used, sizeof(line) - (size_t)used, " %u=%#x/%u", kPins[i], rd(gPin[i], 0), rd(gPin[i], 4) & 3u);
    IOLog("wuji touch: pins %s:%s\n", when, line);
}
// The stream matches (SMR valid, id under mask) for the UFS (0x60), GPI (0x536) and QUP (0x523) streams, as pt_smmu_setup reads.
void smmuDump() {
    const uint32_t nsmr = rd(gSmmu, 0x20) & 0xff;
    const uint16_t sids[] = {0x60, 0x536, 0x523};
    IOLog("wuji touch: smmu idr0=%#x %u stream match registers\n", rd(gSmmu, 0x20), nsmr);
    for (uint16_t sid : sids) {
        bool found = false;
        for (uint32_t i = 0; i < nsmr && i < 128; i++) {
            const uint32_t smr = rd(gSmmu, 0x800 + 4 * i);
            if ((smr & 0x80000000u) && ((sid ^ smr) & ~(smr >> 16) & 0x7fff) == 0) {
                IOLog("wuji touch: smmu sid %#x: SMR %u = %#x S2CR %#x\n", sid, i, smr, rd(gSmmu, 0xc00 + 4 * i));
                found = true;
            }
        }
        if (!found) IOLog("wuji touch: smmu sid %#x: no stream match\n", sid);
    }
    // Every valid stream match, to see the contexts the firmware and hypervisor set up (apfs-37 hung once GPII 1 was programmed
    // with no match for 0x536).
    char line[200]; unsigned used = 0, shown = 0;
    for (uint32_t i = 0; i < nsmr && i < 128; i++) {
        const uint32_t smr = rd(gSmmu, 0x800 + 4 * i);
        if (!(smr & 0x80000000u)) continue;
        used += (unsigned)snprintf(line + used, sizeof(line) - used, " %u:%x/%x>%x", i, smr & 0xffffu, (smr >> 16) & 0x7fffu,
                                   rd(gSmmu, 0xc00 + 4 * i));
        if (++shown % 6 == 0) {IOLog("wuji touch: smr%s\n", line); used = 0;}
    }
    if (used) IOLog("wuji touch: smr%s\n", line);
    IOLog("wuji touch: %u valid stream matches\n", shown);
    // The context banks those matches use (SMMUv2: GR1 one page in, CBAR n at +4n; banks from (1 << (NUMPAGENDXB + 1)) pages,
    // one page each): whether each translates (SCTLR.M), its type (CBAR bits 17:16: 0 stage 2, 1 stage 1 with bypassed stage 2,
    // 3 nested) and tables, to find one that maps one to one for the touch GPI, as pandora's UFS bank does.
    const uint32_t idr1 = rd(gSmmu, 0x24);
    const uint64_t page = (idr1 & 0x80000000u) ? 0x10000 : 0x1000, banks = page << (((idr1 >> 28) & 7u) + 1);
    Window gr1{}, cbs{};
    if (!mapWindow(gr1, kSmmu + page, 0x1000) || !mapWindow(cbs, kSmmu + banks, 8 * page)) {IOLog("wuji touch: no CB windows\n"); return;}
    IOLog("wuji touch: smmu idr1=%#x page %#llx banks at +%#llx, %u banks\n", idr1, page, banks, idr1 & 0xffu);
    for (unsigned n = 0; n < 8; n++) {
        const uint32_t o = (uint32_t)(n * page);
        IOLog("wuji touch: cb%u cbar=%#x cba2r=%#x sctlr=%#x tcr=%#x ttbr0=%#x%08x mair0=%#x fsr=%#x\n", n, rd(gr1, 4 * n),
              rd(gr1, 0x800 + 4 * n), rd(cbs, o), rd(cbs, o + 0x30), rd(cbs, o + 0x24), rd(cbs, o + 0x20), rd(cbs, o + 0x38),
              rd(cbs, o + 0x58));
    }
}

// ---- step 2: pins, SE0 in GPI DMA mode, GPII 1, RPMh, GT9976N ------------------------------------------------------------------

constexpr uint64_t kGpi = 0x01a00000 - 0x10000 + 0x20000 + 0x4000 * 1;   // GPII 1 (pandora PT_GPI_PA)
constexpr uint32_t kDmaSize = 0x4000, kXferMax = 4096;
constexpr uint32_t kEvOff = 0x0000, kTxbOff = 0x2000, kRxbOff = 0x3000, kRing = 64, kEvRing = 256;
constexpr uint32_t ringOff(unsigned k) {return 0x1000u + 0x400u * k;}
constexpr uint32_t gpiCh(unsigned k) {return 0x80u * k;}
constexpr uint32_t gpiChDb(unsigned k) {return 0x2000u + 8u * k;}
constexpr uint32_t kGpiEv = 0x1000, kGpiEvDb = 0x2100, kGpii = 0x3000;
constexpr unsigned kSpiDiv = 1;   // XO / 1 = 19.2 MHz (pandora uses 9.6 MHz; wuji's devicetree allows 30 MHz): half the time each frame read spins
constexpr uint32_t kAvddPpid = 0x88f;   // PMH0110 (SID 8) GPIO 8: pinctrl@8800 holds GPIO 1 at 0x88

Window gGpi;
IOBufferMemoryDescriptor *gDmaMd;
volatile uint8_t *gDma;
uint64_t gDmaPa;
unsigned gWp[2], gEvRp;
bool gDead;

// TLMM CTL: pull [1:0] (1 down, 3 up), func [5:2], drive [8:6] = mA/2-1, OE [9], EGPIO_PRESENT [11], EGPIO_ENABLE [12] (pandora pt_gpio).
void gpio(Window &w, unsigned func, unsigned pull, unsigned ma, int out) {
    if (out >= 0) wr(w, 4, out ? 2u : 0u);
    uint32_t ctl = rd(w, 0) & ~0x3ffu;
    ctl |= pull | (func << 2) | ((ma / 2 - 1) << 6) | (out >= 0 ? 0x200u : 0u);
    if (ctl & (1u << 11)) ctl |= 1u << 12;
    wr(w, 0, ctl);
}

// pandora pt_dma_sync: clean and invalidate by physical address around every hand-over. The page is ordinary cacheable memory:
// apfs-36..40 stopped within ~100 ms of allocating it uncached (kIOMapInhibitCache), whatever the SMMU held.
void dmaSync(uint32_t off, uint32_t len) {flush_dcache64((addr64_t)(gDmaPa + off), len, 1);}
uint32_t gstate(uint32_t ctx) {return (rd(gGpi, ctx) >> 20) & 0xf;}
bool gpiCmd(uint32_t reg, uint32_t v, uint32_t ctx, uint32_t want) {
    wr(gGpi, kGpii + reg, v);
    for (unsigned i = 0; i < 50000; i++) {
        const uint32_t st = gstate(ctx);
        if (st == want) {
            wr(gGpi, kGpii + 0xa0, rd(gGpi, kGpii + 0x90));
            wr(gGpi, kGpii + 0xa4, rd(gGpi, kGpii + 0x94));
            return true;
        }
        if (st == 0xf) break;
        IODelay(1);
    }
    IOLog("wuji touch: GPI cmd %#x -> state %#x (want %u), error log %#x\n", v, gstate(ctx), want, rd(gGpi, kGpii + 0x200));
    return false;
}
// pandora pt_smmu_setup: the GPI and QUP streams to the context the UFS stream (0x60) uses. Idempotent. On wuji that context
// translates (pandora's does not): apfs-34 hung right after the GPI stream (0x536) was matched to it. wuji-touch-smmu picks:
// 0 no stream match: the SMMU's unmatched-stream rule decides (apfs-37: USFCFG 1, unmatched streams fault; the system stopped
// soon after SE0 went to GPI mode); 1 the UFS stream's S2CR, as pandora (apfs-34 stopped); 2 a bypass S2CR (type 1); 3 (default)
// the S2CR of the firmware's own GPI, stream 0xb6 (gpi-dma@a00000), whose context bank (apfs-39: CB3, with its QUP 0xa3) has
// stage-1 translation off (SCTLR 0xe0) and stage 2 bypassed (CBAR type 1): one to one, the condition pandora's UFS bank gives.
int smmuStreams() {
    unsigned mode = 3; PE_parse_boot_argn("wuji-touch-smmu", &mode, sizeof(mode));
    const uint32_t scr0 = rd(gSmmu, 0);
    IOLog("wuji touch: smmu sCR0=%#x (USFCFG %u: unmatched streams %s) sGFSR=%#x mode %u\n", scr0, (scr0 >> 10) & 1u,
          ((scr0 >> 10) & 1u) ? "fault" : "bypass", rd(gSmmu, 0x48), mode);
    if (mode == 0 || mode > 3) return 0;
    const uint16_t sid[] = {0x536, 0x523};
    const uint32_t nsmr = rd(gSmmu, 0x20) & 0xff;
    uint32_t s2cr = 0x10000u; bool found = mode == 2;
    for (uint32_t i = 0; i < nsmr && !found; i++) {
        const uint32_t smr = rd(gSmmu, 0x800 + 4 * i);
        const uint32_t like = mode == 3 ? 0xb6u : 0x60u;
        if ((smr & 0x80000000u) && ((like ^ smr) & ~(smr >> 16) & 0x7fff) == 0) {s2cr = rd(gSmmu, 0xc00 + 4 * i); found = true;}
    }
    if (!found) {IOLog("wuji touch: no stream match to copy (mode %u)\n", mode); return -1;}
    // The free-SMR pick and its writes under the apps-SMMU lock (sheng TouchProbe.cpp's AppsSmmuLock): Wi-Fi and audio pick too.
    AppsSmmuLock smmuGuard;
    if (!smmuGuard.ready()) return -12;
    for (uint16_t id : sid) {
        uint32_t i, freei = ~0u;
        for (i = 0; i < nsmr; i++) {
            const uint32_t smr = rd(gSmmu, 0x800 + 4 * i);
            if (!(smr & 0x80000000u)) {if (freei == ~0u) freei = i; continue;}
            if (((id ^ smr) & ~(smr >> 16) & 0x7fff) == 0) break;
        }
        if (i < nsmr) {IOLog("wuji touch: sid %#x already matched by SMR %u\n", id, i); continue;}
        if (freei == ~0u) return -2;
        IOLog("wuji touch: next: SMR %u = sid %#x -> S2CR %#x\n", freei, id, s2cr); IOSleep(50);
        wr(gSmmu, 0xc00 + 4 * freei, s2cr);
        wr(gSmmu, 0x800 + 4 * freei, 0x80000000u | id);
        IOLog("wuji touch: SMR %u = sid %#x -> S2CR %#x\n", freei, id, rd(gSmmu, 0xc00 + 4 * freei));
    }
    return 0;
}
// pandora pt_gpi_init: stop and reset both channels and the event ring, then allocate, start them.
int gpiInit() {
    const uint32_t lo = (uint32_t)gDmaPa, hi = (uint32_t)(gDmaPa >> 32);
    for (unsigned k = 0; k < 2; k++) {
        if (gstate(gpiCh(k)) == 2) (void)gpiCmd(0x08, (2u << 24) | k, gpiCh(k), 3);
        if (gstate(gpiCh(k))) {(void)gpiCmd(0x08, (9u << 24) | k, gpiCh(k), 1); wr(gGpi, kGpii + 0x08, (10u << 24) | k); IODelay(1000);}
    }
    if (gstate(kGpiEv)) {(void)gpiCmd(0x10, 9u << 24, kGpiEv, 1); wr(gGpi, kGpii + 0x10, 10u << 24); IODelay(1000);}
    bzero((void *)gDma, kDmaSize);
    dmaSync(0, kDmaSize);
    next("GPII 1 interrupt registers", kGpi + kGpii + 0x88);
    wr(gGpi, kGpii + 0x88, 0x4f); wr(gGpi, kGpii + 0xb8, 1); wr(gGpi, kGpii + 0x98, 3); wr(gGpi, kGpii + 0x9c, 1);
    wr(gGpi, kGpii + 0x108, 1); wr(gGpi, kGpii + 0x120, 0xf); wr(gGpi, kGpii + 0x188, 0); wr(gGpi, kGpii + 0x18c, 0);
    wr(gGpi, kGpii + 0x400, 0); wr(gGpi, kGpii + 0x404, 0); wr(gGpi, kGpii + 0x180, 1); wr(gGpi, kGpii + 0x200, 0);
    next("GPII 1 event ring allocate", kGpi + kGpii + 0x10);
    if (!gpiCmd(0x10, 0, kGpiEv, 1)) return -1;
    next("GPII 1 event ring context and doorbell", kGpi + kGpiEv);
    wr(gGpi, kGpiEv + 0x00, 0x10010002u); wr(gGpi, kGpiEv + 0x04, kEvRing * 16);
    wr(gGpi, kGpiEv + 0x08, lo + kEvOff); wr(gGpi, kGpiEv + 0x0c, hi); wr(gGpi, kGpiEvDb + 4, hi);
    for (uint32_t o = 0x20; o <= 0x34; o += 4) wr(gGpi, kGpiEv + o, 0);
    gEvRp = 0;
    wr(gGpi, kGpiEvDb, lo + kEvOff + kEvRing * 16 - 16);
    for (unsigned k = 0; k < 2; k++) {
        next("GPII 1 channel allocate, channel", k);
        if (!gpiCmd(0x08, k, gpiCh(k), 1)) return -2;
        wr(gGpi, gpiCh(k) + 0x00, k ? 0x10000002u : 0x1000000au);
        wr(gGpi, gpiCh(k) + 0x04, kRing * 16);
        wr(gGpi, gpiCh(k) + 0x08, lo + ringOff(k)); wr(gGpi, gpiCh(k) + 0x0c, hi);
        wr(gGpi, gpiChDb(k) + 4, hi);
        wr(gGpi, gpiCh(k) + 0x60, k ? 0x00000010u : 0x00010010u);   // SCRATCH_0: pair channel, protocol 1 (SPI), SE 0
        wr(gGpi, gpiCh(k) + 0x64, 0); wr(gGpi, gpiCh(k) + 0x68, 0); wr(gGpi, gpiCh(k) + 0x6c, 0);
        wr(gGpi, gpiCh(k) + 0x5c, 1);
        gWp[k] = 0;
    }
    for (unsigned k = 0; k < 2; k++) {next("GPII 1 channel start, channel", k); if (!gpiCmd(0x08, (1u << 24) | k, gpiCh(k), 2)) return -3;}
    return 0;
}
// pandora pt_se_init: geni_se_select_mode(GENI_GPI_DMA), the stream matches, the DMA page, GPII 1.
int seInit() {
    const uint32_t fw = rd(gSe, 0x68);
    if (((fw >> 8) & 0xff) != 1) {IOLog("wuji touch: SE0 firmware %#x is not SPI\n", fw); return -1;}
    if (rd(gSe, 0x40) & 1u) {IOLog("wuji touch: SE0 busy (status %#x)\n", rd(gSe, 0x40)); return -2;}
    // apfs-35/36 hung within ~100 ms of these writes (apfs-34 too, with the stream matched): GPII 1's state is read before
    // anything changes, and each group of writes is named first, with the SMMU's global fault status after it.
    IOLog("wuji touch: GPII 1 before set-up: ch0 %#x ch1 %#x ev %#x err log %#x\n", rd(gGpi, gpiCh(0)), rd(gGpi, gpiCh(1)),
          rd(gGpi, kGpiEv), rd(gGpi, kGpii + 0x200));
    next("SE0 interrupt clears", kSe + 0x618);
    wr(gSe, 0xe18, 0); wr(gSe, 0x618, 0xffffffffu); wr(gSe, 0x648, 0xffffffffu); wr(gSe, 0xc44, 0xffffffffu); wr(gSe, 0xd44, 0xffffffffu);
    next("SE0 clock gating and output defaults", kSe + 0x28);
    wr(gSe, 0x28, rd(gSe, 0x28) | 0x7fu); wr(gSe, 0xe30, rd(gSe, 0xe30) | 0xfu); wr(gSe, 0x24, 0x7fu); wr(gSe, 0x20, 1);
    next("SE0 interrupt enables", kSe + 0xe1c);
    wr(gSe, 0xe1c, 0);
    wr(gSe, 0x614, rd(gSe, 0x614) & ~((1u << 0) | (1u << 26) | (1u << 27) | (1u << 30)));
    wr(gSe, 0x644, rd(gSe, 0x644) & ~1u);
    next("SE0 DMA mode and GSI events", kSe + 0x258);
    wr(gSe, 0x258, 1);
    wr(gSe, 0xe18, rd(gSe, 0xe18) | 0xfu);
    IOLog("wuji touch: SE0 in GPI mode: sGFSR=%#x GPII 1 ch0 %#x ch1 %#x ev %#x\n", rd(gSmmu, 0x48), rd(gGpi, gpiCh(0)),
          rd(gGpi, gpiCh(1)), rd(gGpi, kGpiEv));
    IOSleep(200);
    IOLog("wuji touch: 200 ms later: sGFSR=%#x\n", rd(gSmmu, 0x48));
    if (smmuStreams()) return -3;
    gDmaMd = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
        (IOOptionBits)kIODirectionInOut | (IOOptionBits)kIOMemoryPhysicallyContiguous, kDmaSize, 0x0000000ffffff000ULL);
    if (!gDmaMd) {IOLog("wuji touch: no DMA memory\n"); return -4;}
    gDma = (volatile uint8_t *)gDmaMd->getBytesNoCopy();
    gDmaPa = gDmaMd->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone);
    // Only a stream matched to the UFS context (wuji-touch-smmu=1) reaches memory through its stage-1 tables.
    unsigned mode = 3; PE_parse_boot_argn("wuji-touch-smmu", &mode, sizeof(mode));
    if (mode == 1) {
        char why[192] = "";
        const int mapped = wuji_smmu_identity_map(gDmaPa, kDmaSize, why, sizeof(why));
        IOLog("wuji touch: DMA page %#llx, SMMU one-to-one %d (%s)\n", gDmaPa, mapped, why);
        if (mapped) return -5;
    } else {
        IOLog("wuji touch: DMA page %#llx (cacheable)\n", gDmaPa);
    }
    next("GPII 1 reset and start", kGpi);
    IOLog("wuji touch: GPII 1 before: ch0 %#x ch1 %#x ev %#x\n", rd(gGpi, gpiCh(0)), rd(gGpi, gpiCh(1)), rd(gGpi, kGpiEv));
    if (const int err = gpiInit()) return -10 + err;
    IOLog("wuji touch: SE0 SPI over GPII 1, DFS level %d, %u kHz\n", wuji_touch_stats[3], 19200u / kSpiDiv);
    return 0;
}
void tre(unsigned k, uint32_t d0, uint32_t d1, uint32_t d2, uint32_t d3) {
    volatile uint32_t *t = (volatile uint32_t *)(gDma + ringOff(k) + 16 * gWp[k]);
    t[0] = d0; t[1] = d1; t[2] = d2; t[3] = d3;
    dmaSync(ringOff(k) + 16 * gWp[k], 16);
    gWp[k] = (gWp[k] + 1) % kRing;
}
void ringDb(unsigned k) {__asm__ volatile("dsb sy" ::: "memory"); wr(gGpi, gpiChDb(k), (uint32_t)gDmaPa + ringOff(k) + 16 * gWp[k]);}
// wuji: set once the running loop starts (wuji-touch-spin=1 keeps it clear): a transfer whose wire time is long enough first blocks
// on a timer for most of it, then spin-polls the rest. IODelay(1) is under the 50 us idle latency, so every frame read spun a core
// for ~1.45 ms (3410 bytes at 19.2 MHz); bring-up keeps pandora's pure poll.
bool gBlock;
// pandora pt_gpi_wait: drain events until end-of-transfer (code 2) has come from every channel in want. n: the transfer's bytes.
int gpiWait(unsigned want, unsigned n) {
    if (gBlock) {
        const unsigned wire = n * 8u * kSpiDiv * 1000u / 19200u;   // us on the wire at 19.2 MHz / kSpiDiv
        if (wire >= 64u + 100u) delay_for_interval(wire - 100u, NSEC_PER_USEC);   // >= 64 us: above the idle latency, so it blocks
    }
    unsigned seen = 0;
    for (unsigned us = 0; us < 50000; us++) {
        const uint32_t hw = rd(gGpi, kGpiEv + 0x10);
        bool bad = false;
        // wuji: the event doorbell and the IEOB clear only after events were consumed (pandora writes both every microsecond: two
        // device writes with a dsb each, thousands per frame, that change nothing while the ring is empty).
        if (hw == (uint32_t)gDmaPa + kEvOff + 16 * gEvRp) {IODelay(1); continue;}
        while (hw != (uint32_t)gDmaPa + kEvOff + 16 * gEvRp) {
            dmaSync(kEvOff + 16 * gEvRp, 16);
            volatile uint32_t *e = (volatile uint32_t *)(gDma + kEvOff + 16 * gEvRp);
            const uint32_t d2 = e[2], d3 = e[3];
            gEvRp = (gEvRp + 1) % kEvRing;
            const unsigned code = d2 >> 24, type = (d3 >> 16) & 0xff, ch = d3 >> 24;
            if (code == 16 || type == 0xff || ch >= 2) {bad = true; IOLog("wuji touch: GPI event %#x %#x\n", d2, d3);}
            else if (type == 0x22 && code == 2) seen |= 1u << ch;
        }
        wr(gGpi, kGpiEvDb, (uint32_t)gDmaPa + kEvOff + 16 * ((gEvRp + kEvRing - 1) % kEvRing));
        wr(gGpi, kGpii + 0xc0, 1);
        if (bad) return -1;
        if ((seen & want) == want) return 0;
        IODelay(1);
    }
    return -2;
}
// pandora pt_spi: one full-duplex transfer, chip select held for its length. tx null sends 0xff.
int spi(const uint8_t *tx, uint8_t *rx, unsigned n) {
    if (gDead || !n || n > kXferMax) return -1;
    volatile uint8_t *txb = gDma + kTxbOff, *rxb = gDma + kRxbOff;
    for (unsigned i = 0; i < n; i++) txb[i] = tx ? tx[i] : 0xff;
    dmaSync(kTxbOff, n);
    dmaSync(kRxbOff, n);
    const uint32_t hi = (uint32_t)(gDmaPa >> 32);
    tre(1, (uint32_t)gDmaPa + kRxbOff, hi, n, 0x00100200u);
    tre(0, 0x03000004u, 0, ((uint32_t)wuji_touch_stats[3] << 16) | kSpiDiv, 0x00220001u);   // CONFIG0: 8-bit, mode 0, clock
    tre(0, 3u, 0, n, 0x00200801u);                                                          // GO: full duplex, RX length
    tre(0, (uint32_t)gDmaPa + kTxbOff, hi, n, 0x00100200u);
    ringDb(1); ringDb(0);
    const int err = gpiWait(3u, n);
    if (err) {
        static unsigned fails;
        if (fails++ < 10) IOLog("wuji touch: SPI over GPI failed %d (n %u), ch0 %#x ch1 %#x err log %#x\n", err, n,
                                rd(gGpi, gpiCh(0)), rd(gGpi, gpiCh(1)), rd(gGpi, kGpii + 0x200));
        if (gpiInit()) {gDead = true; WUJI_LOG("wuji touch: GPII 1 did not come back after a failed transfer: SPI off for this boot\n");}
        return err;
    }
    dmaSync(kRxbOff, n);
    if (rx) for (unsigned i = 0; i < n; i++) rx[i] = rxb[i];
    return 0;
}

// ---- RPMh: L4B_E0 on (pandora pt_rpmh_vote, resource name from wuji's iovdd-supply) ----
// Through the apps RSC DRV 2 owner (Sm8850Platform/Sm8850Rpmh.c: the one lock every voter shares, sheng QcomRpmh.c's request,
// this file's former completion poll). The request is unchanged: one TCS, voltage 1800 mV, mode 7 (high power), enable, as
// apfs-35..118 voted it (TCS0 done=1 cmd-status 0x10101 x3).
int rpmhVote() {
    QcomRpmhResource r = {};
    int err = wuji_rpmh_find("L4B_E0", &r);
    IOLog("wuji touch: cmd-db L4B_E0 addr=%#x slave=%u -> %d\n", r.address, WUJI_RPMH_SLAVE(r.address), err);
    if (err) return -3;
    if (WUJI_RPMH_SLAVE(r.address) != WUJI_RPMH_VRM || (r.address & 15u)) return -2;
    const uint32_t addrs[3] = {r.address, r.address + 8, r.address + 4}, vals[3] = {1800, 7, 1};   // voltage (mV), mode, enable
    unsigned t = ~0u;
    err = wuji_rpmh_write(addrs, vals, 3, &t);
    IOLog("wuji touch: L4B_E0 1800 mV vote TCS%u -> %d\n", t, err);
    return err == ETIMEDOUT ? -8 : err == EBUSY ? -4 : err ? -1 : 0;
}

// ---- GT9976N (Berlin-D framing, GT9976N_PROTOCOL.md section 1) ----
// wuji: the large buffers (SPI, frame, IC info, baseline, deltas) come from one IOMallocZeroData block (allocBuffers, before step 2):
// native __DATA overlaps retained segments, so no big static or global arrays (they were ~29 KB of __bss).
uint8_t *gTx, *gRx, *gFrame, *gInfo;
int gdixRead(uint32_t addr, uint8_t *data, unsigned len) {
    if (len + 8 > kXferMax) return -1;
    gTx[0] = 0xf1; OSWriteBigInt32(gTx, 1, addr); memset(gTx + 5, 0xff, 3 + len);
    const int err = spi(gTx, gRx, len + 8);
    if (!err) memcpy(data, gRx + 8, len);
    return err;
}
int gdixWrite(uint32_t addr, const uint8_t *data, unsigned len) {
    if (len + 5 > kXferMax) return -1;
    gTx[0] = 0xf0; OSWriteBigInt32(gTx, 1, addr); memcpy(gTx + 5, data, len);
    return spi(gTx, nullptr, len + 5);
}
void hexLog(const char *what, uint32_t addr, const uint8_t *b, unsigned n) {
    for (unsigned o = 0; o < n; o += 32) {
        char line[3 * 32 + 1]; unsigned used = 0;
        for (unsigned i = o; i < n && i < o + 32; i++) used += (unsigned)snprintf(line + used, sizeof(line) - used, "%02x ", b[i]);
        IOLog("wuji touch: %s %#x+%03x: %s\n", what, addr, o, line);
    }
}
void avddDump() {
    const uint8_t regs[] = {0x04, 0x05, 0x08, 0x10, 0x40, 0x41, 0x42, 0x44, 0x45, 0x46};
    char line[160]; unsigned used = 0;
    for (uint8_t r : regs) {
        uint8_t v = 0; const int err = wuji_spmi_read8(kAvddPpid, r, &v);
        used += (unsigned)(err ? snprintf(line + used, sizeof(line) - used, " %02x=E%d", r, err) : snprintf(line + used, sizeof(line) - used, " %02x=%02x", r, v));
    }
    IOLog("wuji touch: avdd PMH0110 GPIO 8 (ppid %#x):%s\n", kAvddPpid, line);
}

// ---- frames (GT9976N_PROTOCOL.md sections 7-8; addresses from the IC-info misc record 0x78, apfs-41) ----
// apfs-43: the frame header (sync 0x80, sum8 checksum, cur_frame_len 3402, 7 packages, index advancing) is at 0x10474, the first
// address of IC-info record 0xa0 (which also holds 1600 x 2560); the misc record's 0x5c000 is not it. Small signed 16-bit deltas
// sit at 0x1577c (misc fw_buffer_addr) and 0x13534, values near 0x2780 (raw) at 0x12694 and 0x13714.
constexpr uint32_t kFrameAddr = 0x10474;   // cmd_addr 0x10274, reply 0x10284, fw state 0x10318
bool irqAsserted() {return !(rd(gPin[5], 4) & 1u);}   // GPIO 158, active low
// One frame as goodix_thp_get_frame reads it: the 16-byte header (sync 0x80, index, cur_frame_len, data_en, sum8 checksum), then the
// whole frame, header included, in one read. 0 and the length, or a negative step.
// wuji: 1 when the header's index is last (the frame was read before: the IRQ line stays low after the edge), before the whole frame
// is read again (a 3.4 KB transfer per repeat). The whole frame's own header must check too and agree with the first read (sync,
// index, length): a frame the firmware rewrote between the two reads is not used (-5).
bool headerOk(const uint8_t *h) {
    unsigned sum = 0; for (unsigned i = 0; i < 14; i++) sum += h[i];
    return (sum & 0xffff) == (unsigned)(h[14] | h[15] << 8);
}
int readFrame(uint8_t *frame, unsigned cap, unsigned *len, unsigned last) {
    uint8_t h[16];
    if (gdixRead(kFrameAddr, h, 16)) return -1;
    if (!headerOk(h)) return -2;
    if ((unsigned)(h[1] | h[2] << 8) == last) return 1;
    const unsigned n = (unsigned)(h[3] | h[4] << 8);
    if (n < 16 || n > cap) return -3;
    if (gdixRead(kFrameAddr, frame, n)) return -4;
    if (!headerOk(frame) || memcmp(frame, h, 5)) return -5;
    *len = n;
    return 0;
}
void frameLog(const uint8_t *f, unsigned n) {
    IOLog("wuji touch: frame sync %#x index %u len %u next %u data_en %02x%02x%02x%02x touch %u stylus %u\n", f[0], f[1] | f[2] << 8,
          f[3] | f[4] << 8, f[5] | f[6] << 8, f[10], f[9], f[8], f[7], f[11], f[12]);
    char line[200]; unsigned used = 0;
    for (unsigned o = 16, k = 0; o + 4 <= n && k < f[10] && k < 12; k++) {
        const unsigned plen = f[o] | f[o + 1] << 8, ptype = f[o + 2] | f[o + 3] << 8;
        used += (unsigned)snprintf(line + used, sizeof(line) - used, " %u:%#x@%u", plen, ptype, o);
        if (plen < 4) break;
        o += plen;
    }
    IOLog("wuji touch: packages (%u):%s\n", f[10], line);
}
int frames() {
    uint8_t *const frame = gFrame;
    unsigned seconds = 3; PE_parse_boot_argn("wuji-touch-wait", &seconds, sizeof(seconds));
    // Interrupt-driven first, as the kernel driver: the IRQ line low means a frame is ready.
    unsigned irqs = 0, good = 0, bad = 0;
    for (unsigned ms = 0; ms < seconds * 1000 && good < 4; ms++) {
        if (!irqAsserted()) {IOSleep(1); continue;}
        irqs++;
        unsigned n = 0; const int err = readFrame(frame, kXferMax, &n, 0x10000u);
        if (err) {if (bad++ < 4) IOLog("wuji touch: frame read %d\n", err); IOSleep(5); continue;}
        if (good++ < 3) {frameLog(frame, n); hexLog("frame", kFrameAddr, frame, n < 96 ? n : 96);}
        IOSleep(5);
    }
    IOLog("wuji touch: %u s with IRQ: %u asserted, %u frames, %u bad; IRQ line now %u\n", seconds, irqs, good, bad, irqAsserted() ? 0 : 1);
    if (good) return (int)good;
    // The polled path (inspect goodix_poll_rawdata): clear sync, wait for 0x80.
    const uint8_t zero = 0;
    if (gdixWrite(kFrameAddr, &zero, 1)) return -1;
    for (unsigned ms = 0; ms < 1000; ms += 10) {
        uint8_t h[16];
        if (!gdixRead(kFrameAddr, h, 16) && h[0] == 0x80) {
            unsigned n = 0;
            if (!readFrame(frame, kXferMax, &n, 0x10000u)) {frameLog(frame, n); return 100;}
        }
        IOSleep(10);
    }
    uint8_t h[16] = {}; (void)gdixRead(kFrameAddr, h, 16);
    hexLog("frame header (none ready)", kFrameAddr, h, 16);
    uint8_t state[0x5c]; if (!gdixRead(0x10318, state, sizeof(state))) hexLog("fw state", 0x10318, state, sizeof(state));
    return 0;
}

// ---- fingers from the mutual grid (pandora tc_thp_frame), published as UniXNU-sheng's TouchProbe.cpp publishes ----
// apfs-44: every frame holds 7 packages; type 0x0a (2488 bytes at 186) is the mutual grid, its samples from package + 12
// (GT9976N_PROTOCOL.md 8.2): 28 drive x 44 sense signed 16-bit values. The sample order is sense-major in Berlin (assumed: row = sense,
// 44 rows of 28 along the panel's 1600 pixels; wuji-touch-swap=1 reads 28 rows of 44). Contacts go out in the units NativeHidInput
// scales from (x 0..30480, y 0..20320, each mapped to 0..32767), the seqlock odd while they change, then the sink is told.
}
extern "C" {
volatile uint32_t native_touch_seq, native_touch_count;
volatile int native_touch_xs[12], native_touch_ys[12], native_touch_ids[12];
volatile int32_t wuji_touch_frames[8];   // [0] frames, [1] bad, [2..3] delta min/max, [4] contacts now, [5] publishes, [6..7] raw min/max
}
namespace {
void (*volatile gSink)(void *);
void *volatile gSinkContext;
constexpr unsigned kMax = 10, kXUnits = 30480, kYUnits = 20320;
int gPeriodLo, gPeriodHi;
int gFrameHi;                      // the last frame's highest delta (the idle read rate looks at it)
unsigned gIdleReads, gIdleSlept;
unsigned gActive;
// wuji: the sense-channel common mode (thpFrame): the largest channel level this log period, its channel, the frames where it reached
// half the threshold (a ghost's worth), and the mutual package's scan frequency (tx1_freq, package + 10) and its changes.
int gSenseWorst; unsigned gSenseAt, gSenseFrames, gSenseOff, gTxFreq, gTxFreqChanges;
void publish(uint32_t mask, const int *px, const int *py) {
    unsigned count = 0;
    native_touch_seq = native_touch_seq + 1;
    __asm__ volatile("dmb ish" ::: "memory");
    for (unsigned id = 0; id < kMax; id++) {
        if (!(mask & (1u << id))) continue;
        native_touch_ids[count] = (int)id; native_touch_xs[count] = px[id]; native_touch_ys[count] = py[id]; count++;
    }
    native_touch_count = count;
    __asm__ volatile("dmb ish" ::: "memory");
    native_touch_seq = native_touch_seq + 1;
    wuji_touch_frames[4] = (int32_t)count; wuji_touch_frames[5] = wuji_touch_frames[5] + 1;
    if (void (*sink)(void *) = __atomic_load_n(&gSink, __ATOMIC_ACQUIRE)) sink(gSinkContext);
}
// apfs-45: the 0x0a grid is raw counts, not deltas (on screen: phantom touches all over, the Clock app opened by itself). As the
// Goodix host algorithm does with the firmware's reference, a baseline is taken here: the mean of the first 32 frames (nothing on the
// glass at boot), then each cell's delta = baseline - raw (a finger lowers mutual capacitance; wuji-touch-sign=1 flips it), and cells
// well under the threshold follow slow drift (1/64 per frame). A frame with more than 5 peaks is noise and is not published.
struct Thp {unsigned thr, swap, flip, logs, sign;} gThp = {150, 0, 0, 0, 0};
constexpr unsigned kCells = 28 * 44, kBaseFrames = 32;
constexpr unsigned kLogBudget = 20;
unsigned gDupFrames;   // frames read again (same index) and skipped
nvt_touch_core *gCore;   // WujiTouchCore.c's state (12 KB), allocated when the loop starts: kept out of the kernel's __DATA
int32_t *gBase;   // baseline x 64 (allocBuffers)
int16_t *gDelta;
int32_t *gRawDelta;   // thpFrame's scratch
unsigned gBaseCount;
// wuji: one zeroed block for every large buffer (16-byte aligned pieces: the 32-bit arrays first, kCells * 2 is a multiple of 16).
bool allocBuffers() {
    const size_t size = kCells * (2 * sizeof(int32_t) + sizeof(int16_t)) + 3 * kXferMax + 256;
    uint8_t *p = static_cast<uint8_t *>(IOMallocZeroData(size));
    if (!p) return false;
    gBase = reinterpret_cast<int32_t *>(p); gRawDelta = gBase + kCells; gDelta = reinterpret_cast<int16_t *>(gRawDelta + kCells);
    gTx = reinterpret_cast<uint8_t *>(gDelta + kCells); gRx = gTx + kXferMax; gFrame = gRx + kXferMax; gInfo = gFrame + kXferMax;
    return true;
}
void thpFrame(const uint8_t *d, unsigned rows, unsigned cols) {
    int rawLo = 0x7fff, rawHi = -0x8000;
    // apfs-45: raw about 10000 per cell, and the whole frame moves by +-150 from one frame to the next (common mode), so the
    // frame's mean delta is taken off every cell as well.
    int32_t *const delta = gRawDelta;
    long sum = 0;
    for (unsigned i = 0; i < kCells; i++) {
        const int raw = (int)(int16_t)(d[2 * i] | (d[2 * i + 1] << 8));
        if (raw < rawLo) rawLo = raw; if (raw > rawHi) rawHi = raw;
        if (gBaseCount < kBaseFrames) {gBase[i] += raw * 64 / (int)kBaseFrames; continue;}
        delta[i] = gBase[i] / 64 - raw; if (gThp.sign) delta[i] = -delta[i];
        sum += delta[i];
    }
    wuji_touch_frames[6] = rawLo; wuji_touch_frames[7] = rawHi;
    if (gBaseCount < kBaseFrames) {if (++gBaseCount == kBaseFrames) IOLog("wuji touch: baseline from %u frames, raw %d..%d\n", kBaseFrames, rawLo, rawHi); return;}
    const int common = (int)(sum / (long)kCells);
    // apfs-46: what noise was left came in runs that start at multiples of 44 samples (616, 1056, 264, ...): the grid is 28 drive
    // lines of 44 sense samples, and each drive line moves as a whole. Each line's median comes off it too (a finger covers a few
    // samples of a line, so the median stays the line's own level).
    static int32_t lineLevel[28];
    for (unsigned l = 0; l < 28; l++) {
        int32_t v[44];
        for (unsigned k = 0; k < 44; k++) {
            int32_t x = delta[l * 44 + k] - common; unsigned j = k;
            while (j && v[j - 1] > x) {v[j] = v[j - 1]; j--;}
            v[j] = x;
        }
        lineLevel[l] = (v[21] + v[22]) / 2;
    }
    // wuji: the same along the other axis. Across all boots to v7-verify-1, 301 of the 355 contacts that lasted 1-3 frames lay in one
    // band, y 2262..2377 (sense samples 39-40), spread evenly over the whole width; half came more than 5 s after any real contact, so
    // no hand made them: one sense channel moving as a whole in every drive line, which the drive-line median above cannot see (it
    // is 1 of 44 samples there). The Goodix host algorithm (libgdix_tsa DenoiseMutualDiff) takes the common mode off both axes; each
    // sample's median over the 28 drive lines comes off it (a finger covers 2-4 of them, so the median stays the channel's own level).
    static int32_t senseLevel[44];
    int senseWorst = 0; unsigned senseAt = 0;
    for (unsigned k = 0; k < 44; k++) {
        int32_t v[28];
        for (unsigned l = 0; l < 28; l++) {
            int32_t x = delta[l * 44 + k] - common - lineLevel[l]; unsigned j = l;
            while (j && v[j - 1] > x) {v[j] = v[j - 1]; j--;}
            v[j] = x;
        }
        senseLevel[k] = (v[13] + v[14]) / 2;
        const int a = senseLevel[k] < 0 ? -senseLevel[k] : senseLevel[k];
        if (a > senseWorst) {senseWorst = a; senseAt = k;}
    }
    if (!gSenseOff) {
        if (senseWorst > gSenseWorst) {gSenseWorst = senseWorst; gSenseAt = senseAt;}
        if (senseWorst >= (int)gThp.thr / 2) gSenseFrames++;
    }
    for (unsigned i = 0; i < kCells; i++) {
        const int sense = gSenseOff ? 0 : senseLevel[i % 44];
        int v = delta[i] - common - lineLevel[i / 44] - sense;
        if (v > 32767) v = 32767; if (v < -32768) v = -32768;
        gDelta[i] = (int16_t)v;
        // cells far from any touch follow slow drift (1/64 a frame), common mode included in the baseline's view
        // wuji (apfs-100: phantom contacts from 88 s to the end, deltas down to -380 and up to +496 with no finger): a cell far below
        // its baseline (raw above it, which no finger makes) takes the new level within a few frames, and while nothing is down every
        // cell follows slowly, whatever its delta: a cell left above thr/4 never followed before and grew into a contact.
        const int shift = common + lineLevel[i / 44] + sense;
        const int raw = (int)(int16_t)(d[2 * i] | (d[2 * i + 1] << 8)) + (gThp.sign ? -shift : shift);
        if (v < (int)gThp.thr / 4 && v > -(int)gThp.thr / 4) gBase[i] += (raw * 64 - gBase[i]) / 64;
        else if (v <= -(int)gThp.thr / 2) gBase[i] += (raw * 64 - gBase[i]) / 8;
        else if (!gActive) gBase[i] += (raw * 64 - gBase[i]) / 256;
    }
    // wuji: fingers from UniXNU-sheng's touch core (WujiTouchCore.c: steepest-ascent blobs, a centroid over each blob above 30 % of its
    // peak, edge compensation, least-cost tracking, a two-frame onset, dropout grace and an adaptive low-pass filter), on the grid's
    // real geometry: all 44 samples of a drive line at their own centres. Sample 43, the bottom edge in portrait, is a real line but
    // the noisiest (apfs-47: every false peak left was there), so it counts half: a finger on the edge still reaches the down threshold.
    if (!gCore) return;
    int lo = 0x7fff, hi = -0x8000;
    for (unsigned i = 0; i < kCells; i++) {
        if (i % 44 == 43) gDelta[i] = (int16_t)(gDelta[i] / 2);
        if (gDelta[i] < lo) lo = gDelta[i]; if (gDelta[i] > hi) hi = gDelta[i];
    }
    wuji_touch_frames[2] = lo; wuji_touch_frames[3] = hi;
    gFrameHi = hi;
    // The extremes over the whole 2 s log period: the line above keeps one frame of it, which misses a short touch (v15-daily: no contact
    // all boot and no way to tell a finger below the threshold from none).
    if (lo < gPeriodLo) gPeriodLo = lo;
    if (hi > gPeriodHi) gPeriodHi = hi;
    (void)rows; (void)cols;
    struct nvt_contact out[kMax];
    const int n = nvt_touch_process(gCore, gDelta, out, (int)kMax);
    uint32_t mask = 0; int px[kMax], py[kMax];
    // wuji: each id's last position (panel px) and frames down, for the 'up' log.
    static int lastX[kMax], lastY[kMax]; static unsigned age[kMax];
    for (int k = 0; k < n; k++) {
        const int id = out[k].tracking_id - 1;
        if (id < 0 || id >= (int)kMax) continue;
        // Core y: across the short side (drive lines, 0..16000), x: along the long side (samples, 0..25600); HID x follows the
        // short side (0..kXUnits), HID y the long side, as before. wuji-touch-flip bit 0 mirrors HID x, bit 1 HID y.
        int hx = (int)((long)out[k].y * kXUnits / NVT_SHORT_AXIS_MAX), hy = (int)((long)out[k].x * kYUnits / NVT_LONG_AXIS_MAX);
        if (gThp.flip & 1u) hx = (int)kXUnits - 1 - hx;
        if (gThp.flip & 2u) hy = (int)kYUnits - 1 - hy;
        px[id] = hx; py[id] = hy; mask |= 1u << id;
        if (!(gActive & (1u << id))) age[id] = 0;
        age[id]++; lastX[id] = out[k].y / 10; lastY[id] = out[k].x / 10;
        // wuji: up to kLogBudget down/up lines every 2 s (touchLoop resets gThp.logs), not 40 for the whole boot (spent by ~63 s).
        if (!(gActive & (1u << id)) && gThp.logs < kLogBudget) {
            gThp.logs++;
            WUJI_LOG("wuji touch: down %d at %d,%d px (peak %d, %d nodes)\n", id, out[k].y / 10, out[k].x / 10, out[k].peak, out[k].area);
        }
    }
    // wuji: contacts that have not moved 30 px for 8 s (about 1000 frames) are taken for a stale baseline, not fingers: they are
    // lifted and the baseline is taken again (32 frames), as touch firmware recalibrates under a stuck touch.
    static int anchorX[kMax], anchorY[kMax]; static uint32_t anchorMask; static unsigned still;
    bool same = mask != 0 && mask == anchorMask, rebased = false;
    for (unsigned id = 0; id < kMax && same; id++)
        if (mask & (1u << id)) same = px[id] - anchorX[id] < 600 && anchorX[id] - px[id] < 600 && py[id] - anchorY[id] < 250 && anchorY[id] - py[id] < 250;
    if (!same) {
        anchorMask = mask; still = 0;
        for (unsigned id = 0; id < kMax; id++) if (mask & (1u << id)) {anchorX[id] = px[id]; anchorY[id] = py[id];}
    } else if (++still >= 1000) {
        static unsigned rebases;
        if (rebases++ < 20) WUJI_LOG("wuji touch: contacts %#x still for 8 s: lifted, baseline taken again\n", mask);
        nvt_touch_reset(gCore);
        for (unsigned i = 0; i < kCells; i++) gBase[i] = 0;
        gBaseCount = 0; anchorMask = 0; still = 0; mask = 0; rebased = true;   // logged above: no 'up' lines
    }
    if (mask == 0 && gActive == 0) return;   // nothing down before or now: no report
    // wuji: lifts, with the core's reason (NVT_MISS_*: 0 none, 1 far, 2 weak, 3 palm, 4 taken) and frames down.
    for (unsigned id = 0, lifted = rebased ? 0u : gActive & ~mask; id < kMax && lifted; id++) {
        if (!(lifted & (1u << id)) || gThp.logs >= kLogBudget) continue;
        gThp.logs++;
        WUJI_LOG("wuji touch: up %u at %d,%d px after %u frames (reason %u)\n", id, lastX[id], lastY[id], age[id],
                 (unsigned)gCore->end_reason[id + 1]);
    }
    gActive = mask;
    publish(mask, px, py);
}
// wuji: contacts are lifted only by thpFrame, which runs only on a new frame: when frames stop (read errors, SPI dead, firmware stuck on
// one index, the panel not scanning) every reported finger stayed down in backboardd. touchLoop lifts them all after 250 ms without a
// new frame (120 Hz while touched: 30 frames), and only after 32 looks at the line, so a loop that was not scheduled for a while
// reads the waiting frame first.
void liftStalled() {
    static unsigned logs;
    if (logs++ < 20)
        WUJI_LOG("wuji touch: no new frame for 250 ms with contacts %#x down: lifted (%d bad frames, SPI dead %d)\n", gActive,
                 wuji_touch_frames[1], gDead ? 1 : 0);
    if (gCore) for (unsigned s = 0; s < NVT_SLOTS; s++) gCore->slots[s].active = 0;
    gActive = 0;
    publish(0, nullptr, nullptr);
}
// wuji-touch-swipe=<uptime s>: test only (off unless set). Nothing in an unattended boot touched the screen, so v13 and v15 passed while the
// interface stopped at the first real touch (v15-pm1-1, 77.7 s). From that uptime the loop publishes the first 20 gestures logged there
// (contact, first and last position, times in ms), in a straight line each, 120 reports a second, 3 times 30 s apart, through the same path
// as a finger. A plain swipe by contact 0 (v16) did not stop anything.
struct TestGesture {int16_t id; int32_t start, x0, y0, end, x1, y1;};
const TestGesture kGestures[] __attribute__((section("__DATA_CONST,__const"))) = {
    {1, 736, 250, 2543, 977, 402, 1823},
    {0, 1791, 21, 1933, 4375, 213, 1899},
    {1, 4679, 741, 2549, 4859, 495, 2027},
    {0, 5157, 656, 2516, 5642, 332, 2271},
    {1, 6163, 559, 2541, 6359, 644, 1891},
    {0, 6870, 1534, 20, 7200, 1392, 893},
    {1, 7721, 782, 2451, 7850, 812, 2025},
    {0, 8454, 707, 2535, 8883, 619, 1940},
    {1, 9129, 639, 2532, 9275, 564, 1958},
    {0, 9500, 644, 2530, 9658, 478, 1901},
    {1, 10052, 574, 2540, 10200, 550, 2123},
    {0, 10467, 633, 2548, 10715, 478, 2117},
    {1, 12049, 579, 2491, 12765, 631, 2455},
    {0, 13599, 640, 2509, 13657, 640, 2509},
    {0, 14224, 682, 2453, 14281, 699, 2452},
    {0, 15426, 649, 2489, 15523, 654, 2490},
    {1, 15917, 643, 2504, 16040, 676, 2455},
    {0, 16436, 652, 2498, 16706, 623, 2392},
    {1, 16881, 667, 2504, 17115, 607, 2261},
    {0, 17416, 668, 2486, 17556, 597, 2237},
};
uint64_t uptimeMs() {uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000000ull;}
void testSwipe(unsigned first) {
    static unsigned done;
    constexpr unsigned kGestureCount = sizeof(kGestures) / sizeof(kGestures[0]);
    static int rounds; if (!rounds) {int rot = 0; static const char kRot[] __attribute__((section("__DATA_CONST,__const"))) = "wuji-rot-test"; PE_parse_boot_argn(kRot, &rot, sizeof(rot)); rounds = rot > 0 ? 1 : 3;}
    if (!first || done >= (unsigned)rounds * kGestureCount || gActive) return;
    const TestGesture &g = kGestures[done % kGestureCount];
    const uint64_t base = first * 1000ull + 30000ull * (done / kGestureCount);
    if (uptimeMs() < base + (uint64_t)g.start) return;
    if (done % kGestureCount == 0) WUJI_LOG("wuji touch: test gestures, round %u\n", done / kGestureCount + 1);
    done++;
    int px[kMax] = {}, py[kMax] = {};
    const int length = g.end - g.start;
    const uint64_t begin = uptimeMs();
    for (int t = 0; t <= length; t = (int)(uptimeMs() - begin)) {
        int hx = (g.x0 + (g.x1 - g.x0) * t / length) * (int)kXUnits / 1600, hy = (g.y0 + (g.y1 - g.y0) * t / length) * (int)kYUnits / 2560;
        if (gThp.flip & 1u) hx = (int)kXUnits - 1 - hx;
        if (gThp.flip & 2u) hy = (int)kYUnits - 1 - hy;
        px[g.id] = hx; py[g.id] = hy;
        publish(1u << g.id, px, py);
        IOSleep(8);
    }
    publish(0, nullptr, nullptr);
    if (done % kGestureCount == 0) WUJI_LOG("wuji touch: test gestures, round %u done\n", done / kGestureCount);
}
// The running loop: a frame whenever the IRQ line is low; while touched every frame, otherwise at most 60 a second (apfs-45 read every frame the panel made, about 120 a
// second, each 3402 bytes with the CPU spinning on the DMA: the tablet ran hot); the grid's range every 2 s.
void touchLoop() {
    uint8_t *const frame = gFrame;
    static const char kSpinArg[] __attribute__((section("__DATA_CONST,__const"))) = "wuji-touch-spin";
    unsigned spin = 0; PE_parse_boot_argn(kSpinArg, &spin, sizeof(spin));
    gBlock = !spin;
    PE_parse_boot_argn("wuji-touch-thr", &gThp.thr, sizeof(gThp.thr));
    PE_parse_boot_argn("wuji-touch-swap", &gThp.swap, sizeof(gThp.swap));
    PE_parse_boot_argn("wuji-touch-flip", &gThp.flip, sizeof(gThp.flip));
    PE_parse_boot_argn("wuji-touch-sign", &gThp.sign, sizeof(gThp.sign));
    {static const char kSenseOff[] __attribute__((section("__DATA_CONST,__const"))) = "wuji-touch-sense-off"; PE_parse_boot_argn(kSenseOff, &gSenseOff, sizeof(gSenseOff));}
    static const char kSwipeArg[] __attribute__((section("__DATA_CONST,__const"))) = "wuji-touch-swipe";
    unsigned swipe = 0; PE_parse_boot_argn(kSwipeArg, &swipe, sizeof(swipe));
    IOLog("wuji touch: running, threshold %u swap %u flip %u\n", gThp.thr, gThp.swap, gThp.flip);
    gCore = static_cast<nvt_touch_core *>(IOMallocZeroData(sizeof(nvt_touch_core)));
    if (!gCore) IOLog("wuji touch: no memory for the touch core\n");
    uint64_t lastLog = mach_absolute_time(), twoSeconds; nanoseconds_to_absolutetime(2000ull * 1000 * 1000, &twoSeconds);
    // As pudding's loop: every frame the panel makes (120 Hz) while a finger is down or was within 150 ms, else a frame per 16 ms.
    uint64_t lastTouch = 0, recent; nanoseconds_to_absolutetime(150ull * 1000 * 1000, &recent);
    uint64_t lastNew = mach_absolute_time(), stall; nanoseconds_to_absolutetime(250ull * 1000 * 1000, &stall);
    unsigned looks = 0, lastIndex = 0x10000u;
    // wuji perf: with nothing on the glass for kIdleAfter the loop reads one frame in about three (idleMs after a frame, the IRQ line
    // looked at every 8 ms) instead of every one: wujistore-tcp-2 read ~80 frames/s all boot with 0 contacts. Any frame whose highest
    // delta reaches half the down threshold (idle noise stays under 25 at 150) or a contact brings the full rate back at once; the
    // first frame of a touch after a quiet spell comes at most idleMs + 8 ms later. wuji-touch-idle-ms=0 keeps the old rate.
    static const char kIdleArg[] __attribute__((section("__DATA_CONST,__const"))) = "wuji-touch-idle-ms";
    unsigned idleMs = 20; PE_parse_boot_argn(kIdleArg, &idleMs, sizeof(idleMs));
    if (idleMs > 50) idleMs = 50;
    uint64_t idleAfter; nanoseconds_to_absolutetime(5000ull * 1000 * 1000, &idleAfter);
    uint64_t lastNear = mach_absolute_time();
    for (;;) {
        const bool quiet = idleMs && !gActive && mach_absolute_time() - lastNear > idleAfter;
        if (looks < 1000) looks++;
        if (swipe) testSwipe(swipe);
        if (gActive && looks >= 32 && mach_absolute_time() - lastNew > stall) liftStalled();
        // wuji: while a finger is down (or was within 150 ms) the IRQ line is looked at every millisecond, not every 4: the panel makes
        // a frame every 8.3 ms, and 4 ms of polling put up to half a frame of jitter on each report.
        if (!irqAsserted()) {IOSleep(gActive || mach_absolute_time() - lastTouch < recent ? 1 : quiet ? 8 : 4); continue;}
        unsigned n = 0;
        // wuji: the IRQ is a falling edge on Android (one per frame); polling its level read the same frame again while the line
        // stayed low (apfs-100: about 340 "frames" a second while touched), which also undid the two-frame onset. A frame whose index
        // repeats the last one is skipped, now from its 16-byte header alone (readFrame 1).
        const int got = readFrame(frame, kXferMax, &n, lastIndex);
        if (got > 0) {gDupFrames++; IOSleep(1); continue;}
        if (got) {wuji_touch_frames[1] = wuji_touch_frames[1] + 1; IOSleep(got == -5 ? 1 : 8); continue;}
        lastIndex = (unsigned)(frame[1] | frame[2] << 8);
        looks = 0; lastNew = mach_absolute_time();
        wuji_touch_frames[0] = wuji_touch_frames[0] + 1;
        for (unsigned o = 16, k = 0; o + 4 <= n && k < frame[10]; k++) {
            const unsigned plen = frame[o] | frame[o + 1] << 8, ptype = frame[o + 2] | frame[o + 3] << 8;
            if (plen < 4 || o + plen > n) break;
            if (ptype == 0x0a && plen >= 12 + 2 * 28 * 44) {
                const unsigned f = frame[o + 10] | frame[o + 11] << 8;
                if (f != gTxFreq) {gTxFreqChanges++; gTxFreq = f;}
                thpFrame(frame + o + 12, 28, 44);
                break;
            }
            o += plen;
        }
        const uint64_t now = mach_absolute_time();
        if (now - lastLog >= twoSeconds) {
            lastLog = now;
            IOLog("wuji touch: %d frames, %d bad, raw %d..%d, delta %d..%d, %d contacts, %d publishes, sink %s\n", wuji_touch_frames[0],
                  wuji_touch_frames[1], wuji_touch_frames[6], wuji_touch_frames[7], wuji_touch_frames[2], wuji_touch_frames[3],
                  wuji_touch_frames[4], wuji_touch_frames[5], gSink ? "set" : "none");
            WUJI_LOG("wuji touch: %u repeated frames skipped, delta %d..%d in this period (threshold %u); idle reads %u (%u ms slept)\n",
                     gDupFrames, gPeriodLo, gPeriodHi, gThp.thr, gIdleReads, gIdleSlept);
            WUJI_LOG("wuji touch: sense common mode max %d on channel %u, %u frames at thr/2 or more%s; scan freq %u (%u changes)\n",
                     gSenseWorst, gSenseAt, gSenseFrames, gSenseOff ? " (not taken off)" : "", gTxFreq, gTxFreqChanges);
            gSenseWorst = 0; gSenseFrames = 0;
            gPeriodLo = gPeriodHi = 0;
            gThp.logs = 0;
            if (gCore)
                WUJI_LOG("wuji touch: core lifts none %lu far %lu weak %lu palm %lu taken %lu, holds bridged %lu, merges %lu, peaks max %lu "
                         "overflows %lu, jitter %lu over %lu frames max %d, smoothed %lu max %d, reference frames %lu\n",
                         gCore->ends[NVT_MISS_NONE], gCore->ends[NVT_MISS_FAR], gCore->ends[NVT_MISS_WEAK], gCore->ends[NVT_MISS_PALM],
                         gCore->ends[NVT_MISS_TAKEN], gCore->holds_bridged, gCore->merges, gCore->peaks_max, gCore->peak_overflows,
                         gCore->jitter_sum, gCore->jitter_frames, gCore->jitter_max, gCore->smoothed_sum, gCore->smoothed_max,
                         gCore->reference_frames);
        }
        if (gActive) lastTouch = now;
        if (gActive || gFrameHi >= (int)gThp.thr / 2) lastNear = now;
        const bool idleNow = idleMs && !gActive && now - lastNear > idleAfter;
        if (idleNow) {gIdleReads++; gIdleSlept += idleMs;}
        IOSleep(now - lastTouch < recent ? 1 : idleNow ? idleMs : 8);   // wuji: idle 8 ms (pudding), not 16: a new touch waited up to 16 ms for its first frame
    }
}

int step2() {
    next("GPII 1 window", kGpi);
    if (!mapWindow(gGpi, kGpi, 0x4000)) return -1;
    const int vote = rpmhVote();
    IOLog("wuji touch: iovdd vote -> %d\n", vote);
    IODelay(510);
    // avdd: pinctrl "active" touch_avdd_active (PMH0110 GPIO 8: function normal, power-source 1, bias-disable, output-enable,
    // output-high, input-disable), in Linux pinctrl-spmi-gpio's LV/MV register order: DIG_VIN_CTL 0x41, DIG_PULL_CTL 0x42 (5 =
    // disabled), DIG_OUT_SOURCE_CTL 0x44 (bit 7 output high, source 0 normal), MODE_CTL 0x40 (1 = output), EN_CTL 0x46 (bit 7).
    // apfs-35 stopped after the SPI pins were set, before this dump printed: each step is named first now.
    next("avdd registers (SPMI read)", kAvddPpid);
    avddDump();
    const uint8_t avdd[][2] = {{0x41, 0x01}, {0x42, 0x05}, {0x44, 0x80}, {0x40, 0x01}, {0x46, 0x80}};
    for (const auto &w : avdd) {
        next("avdd SPMI write, register", w[0]);
        const int err = wuji_spmi_write8(kAvddPpid, w[0], w[1]);
        if (err) {IOLog("wuji touch: avdd write %#x=%#x failed %d\n", w[0], w[1], err); return -4;}
    }
    avddDump();
    // Reset GPIO 7 low (goodix_thp_probe requests it as output low).
    next("reset GPIO 7 low", 7);
    gpio(gPin[4], 0, 0, 2, 0);
    // goodix_thp_power_on: 15 ms after avdd, reset high; Android's power-on delay 100 ms. Then board_init's reset(5 ms).
    IOSleep(15);
    wr(gPin[4], 4, 2u);
    IOSleep(100);
    wr(gPin[4], 4, 0u); IOSleep(10); wr(gPin[4], 4, 2u); IOSleep(5);
    // SPI pins as Android's active state: 48-51 function 1 (qup4_se0), 6 mA, pull-down (pandora). One at a time.
    for (unsigned i = 0; i < 4; i++) {next("SPI pin function 1, GPIO", kPins[i]); gpio(gPin[i], 1, 1, 6, -1);}
    pinsDump("set");
    next("SE0 GPI set-up", kSe);
    if (const int err = seInit()) {IOLog("wuji touch: SE0 GPI set-up failed %d\n", err); return -2;}
    // Chip detect (brl_dev_confirm): AA x5 to 0x10000 and back, up to 3 tries 5 ms apart.
    const uint8_t aa[5] = {0xaa, 0xaa, 0xaa, 0xaa, 0xaa};
    uint8_t back[8] = {};
    int tries = 0, err = 0;
    for (tries = 1; tries <= 3; tries++) {
        err = gdixWrite(0x10000, aa, 5);
        if (!err) err = gdixRead(0x10000, back, 5);
        IOLog("wuji touch: detect %d: err %d read %02x %02x %02x %02x %02x\n", tries, err, back[0], back[1], back[2], back[3], back[4]);
        if (!err && !memcmp(back, aa, 5)) break;
        IOSleep(5);
    }
    wuji_touch_stats[4] = tries;
    if (tries > 3) return -3;
    IOSleep(100);
    uint8_t version[28] = {};
    if (!gdixRead(0x10014, version, sizeof(version))) {
        unsigned sum = 0; for (unsigned i = 0; i < 26; i++) sum += version[i];
        hexLog("version", 0x10014, version, sizeof(version));
        IOLog("wuji touch: version sum %#x stored %#x; rom_pid %.6s patch_pid %.8s sensor %u\n", sum & 0xffff,
              version[26] | (version[27] << 8), (const char *)version, (const char *)version + 10, version[23]);
    }
    if (!gdixRead(0x10070, gInfo, 256)) hexLog("ic-info", 0x10070, gInfo, 256);
    const int got = frames();
    IOLog("wuji touch: frames -> %d\n", got);
    if (got > 0) touchLoop();
    return 0;
}

void touchThread(void *, wait_result_t) {
    unsigned delay = 20; PE_parse_boot_argn("wuji-touch-delay", &delay, sizeof(delay));
    IOSleep(delay * 1000);
    wuji_touch_stats[0] = 1;
    if (!mapWindow(gGcc, kGcc, 0x1f0000) || !mapWindow(gSe, kSe, 0x4000) || !mapWindow(gSmmu, kSmmu, 0x1000)) {fail(1); return;}
    for (unsigned i = 0; i < kPinCount; i++)
        if (!mapWindow(gPin[i], kTlmm + 0x1000ull * kPins[i], 0x1000)) {fail(1); return;}
    next("GCC wrapper 4 clocks", kGcc + kGccVote);
    clockDump("before");
    next("TLMM GPIO 48 (trusted-touch VM list)", kTlmm + 0x1000ull * 48);
    pinsDump("now");
    wuji_touch_stats[0] = 2;
    if (clocks()) {fail(2); return;}
    clockDump("after");
    next("SE0 registers", kSe);
    seDump("now");
    wuji_touch_stats[1] = (int32_t)rd(gSe, 0x68); wuji_touch_stats[2] = (int32_t)rd(gSe, 0x64);
    next("apps SMMU", kSmmu);
    smmuDump();
    wuji_touch_stats[0] = 3;
    IOLog("wuji touch: probe done (SE0 %s)\n", (rd(gSe, 0x64) & 1u) ? "FIFO disabled: GPI DMA only" : "FIFO available");
    unsigned level = 0; PE_parse_boot_argn("wuji-touch", &level, sizeof(level));
    if (level < 2) return;
    if (!allocBuffers()) {WUJI_LOG("wuji touch: no memory for the touch buffers\n"); fail(4); return;}
    const int err = step2();
    wuji_touch_stats[0] = err ? 10 * err : 4;
    IOLog("wuji touch: step 2 -> %d\n", err);
}
}

extern "C" void native_touch_set_sink(void (*sink)(void *), void *context) {
    gSinkContext = context; __atomic_store_n(&gSink, sink, __ATOMIC_RELEASE);
}
extern "C" void wuji_touch_probe(void) {
    unsigned enable = 0;
    if (!PE_parse_boot_argn("wuji-touch", &enable, sizeof(enable)) || enable < 1 || enable > 2) return;
    thread_t thread = nullptr;
    if (kernel_thread_start(touchThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
