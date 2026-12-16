// SPDX-License-Identifier: BSD-2-Clause-Patent
// wuji (SM8850) USB device controller behind Apple's own stack: an adapted copy of UniXNU-sheng drivers/QcomDwc3/QcomDwc3.cpp
// (QcomDwc3 d4e96f3, "QcomDwc3.cpp:N" below). The DWC3 programming model, endpoints, control transfers and everything above them
// (IOUSBDeviceFamily, AppleUSBDeviceMux, configd's USBDeviceConfiguration, lockdownd) stay the unchanged system parts: this class
// only supplies what an Apple SoC subclass of AppleUSBXDCI supplies, namely the register window, the interrupt, power and the PHY.
//
// What changed against sheng, and why:
//  - Only the "inherit" path: `fastboot boot` leaves the controller clocked, powered, in the device role, with the M31 eUSB2 PHY
//    and its NXP repeater trained (milestone 1, WujiUsb.cpp, and data-a-live's pandora on the same SoC). So powerRails, gdsc,
//    clocksAndResets, the SPMI repeater, phyInit, the PS5169 retimer and the QMP PHY (QcomDwc3.cpp:63-343, all SM8550 values) are
//    left out; in their place the GCC USB30_PRIM gate of WujiUsb.cpp survey() decides whether the state is the inherited one.
//  - High speed only (gSuperSpeed stays false: QcomDwc3.cpp:539 clears DCFG's speed field at every controller reset).
//  - SMMU: wuji's bootloader already matches stream 0x40 (SMR 5 -> S2CR 4 -> bank 4, stage 1 with stage 2 bypassed, SCTLR.M 0: DMA
//    at physical addresses but with the device's own, non-cacheable attributes). sheng claims a free SMR and bank and refuses a stream
//    that is already matched (QcomDwc3.cpp:368). Here the bank the existing S2CR selects gets sheng's table and context registers in
//    place (QcomDwc3.cpp:381-406), provided no other stream shares it and nobody enabled it; SMR and S2CR are not written.
//  - Device role only: no xHCI subclass, no UCSI, no role thread. The cable is reported as a USB host once, after the start
//    (QcomDwc3.cpp:732-735), as sheng does when the charger's online value stands in for UCSI.
//  - The interrupt (INTID 165, SPI 133: the same line on SM8850) through ArmCpu's armcpu_spi_attach, weak-imported as WujiSoccp.cpp.
//  - IOLog -> WUJI_LOG and every string in __DATA_CONST (wuji's __TEXT is full); every register region named before its first access.
#include "OriginalUsbXdciABI.h"
#include "WujiLog.h"
#include "WujiUsbXdci.h"
#include <IOKit/IOLib.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
extern "C" {
int armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *) __attribute__((weak_import));
int armcpu_spi_mask(uint32_t, bool) __attribute__((weak_import));
// QcomDwc3.cpp:25-36 (layout kept for BootLog.c's [usb] rows; WujiUsbXdci.h says which wuji fills).
volatile uint32_t native_usb_stats[54];
}
namespace {
#define XDCI_TEXT(name, text) const char name[] __attribute__((section("__DATA_CONST,__const"))) = text
XDCI_TEXT(kWhatGcc, "GCC USB30_PRIM");
XDCI_TEXT(kWhatWindow, "DWC3 global and device registers (Apple window)");
XDCI_TEXT(kWhatScratch, "DWC3 QSCRATCH");
XDCI_TEXT(kWhatSmmu, "APPS SMMU (stream table, context bank of stream 0x40)");
XDCI_TEXT(kWhatBank, "APPS SMMU context bank of stream 0x40 (identity table, M on)");
XDCI_TEXT(kNubName, "usb-drd0");
XDCI_TEXT(kBusNumber, "bus-number");
XDCI_TEXT(kConfigurationString, "configuration-string");
XDCI_TEXT(kStandardMuxOnly, "standardMuxOnly");
XDCI_TEXT(kU1Disable, "u1-init-disable");
XDCI_TEXT(kU2Disable, "u2-init-disable");
XDCI_TEXT(kCableType, "AppleUSBCableType");
XDCI_TEXT(kUsbHost, "USBHost");
XDCI_TEXT(kDone, "done");
XDCI_TEXT(kTimedOut, "TIMED OUT");
XDCI_TEXT(kIdentityOn, "identity on");
XDCI_TEXT(kRefused, "REFUSED");
XDCI_TEXT(kAttached, "attached");
XDCI_TEXT(kNotAttached, "NOT attached");

// QcomDwc3.cpp:39-42, wuji: GCC's USB30_PRIM block (gcc-kaanapali.c 0x39000.., WujiUsbSoc.h QUD_GCC_BASE) instead of the whole GCC,
// the APPS SMMU mapped to 1 MiB (wuji: 128 global pages + 81 banks = 0xd1000, past sheng's 0xd0000).
constexpr uint64_t kCore = 0x0a600000, kAppleWindow = kCore + 0xc000, kQscratch = kCore + 0xf8800, kGccUsb = 0x00139000,
    kSmmu = 0x15000000;
constexpr uint32_t kSmmuBytes = 0x100000, kIrq = 133 + 32, kSid = 0x40, kClkOff = 1u << 31;
struct Region {IOMemoryMap *map; volatile uint32_t *va;};
Region gGcc, gScratch, gWindow;
bool gSuperSpeed;
void stage(int value) {native_usb_stats[0] = (uint32_t)value;}
bool mapRegion(Region &r, uint64_t pa, uint64_t bytes) {   // QcomDwc3.cpp:48-54
    IODeviceMemory *d = IODeviceMemory::withRange(pa, bytes);
    r.map = d ? d->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    OSSafeReleaseNULL(d);
    r.va = r.map ? reinterpret_cast<volatile uint32_t *>(r.map->getVirtualAddress()) : nullptr;
    return r.va != nullptr;
}
void barrier() {__asm__ volatile("dsb sy" ::: "memory");}
bool waitBits(volatile uint32_t *reg, uint32_t mask, uint32_t value, unsigned ms) {   // QcomDwc3.cpp:56-62
    for (unsigned i = 0; i < ms * 10; ++i) {
        if ((*reg & mask) == value) return true;
        IODelay(100);
    }
    return (*reg & mask) == value;
}
// WujiUsb.cpp next(): before the first access to each register region; a bus hang leaves the name as the last line, and the pause
// lets wuji_ufs.c copy the console ring to the log file first.
void next(const char *what, uint64_t pa, unsigned ms) {
    WUJI_LOG("wuji xdci: next: first access to %s at %#llx\n", what, pa);
    IOSleep(ms);
}
// dwc3_qcom_select_utmi_clk: no PIPE clock until the QMP PHY runs (QcomDwc3.cpp:215-221, verbatim; wuji-f WUJI_F_XDCI_UTMI only).
void selectUtmiClock() {
    volatile uint32_t *cfg = gScratch.va + 0x8 / 4;
    *cfg = *cfg | 1u << 8; barrier(); IOSleep(1);
    *cfg = *cfg | 1u | 1u << 3; barrier(); IOSleep(1);
    *cfg = *cfg & ~(1u << 8); barrier();
}
void vbusOverride(bool on) {   // QcomDwc3.cpp:222-228, verbatim (WujiUsbSoc.h: the same HS_PHY_CTRL bits on SM8850)
    volatile uint32_t *ss = gScratch.va + 0x30 / 4, *hs = gScratch.va + 0x10 / 4;
    const uint32_t ssBits = 1u << 24, hsBits = 1u << 20 | 1u << 28;
    if (on) {*ss = *ss | ssBits; *hs = *hs | hsBits;} else {*ss = *ss & ~ssBits; *hs = *hs & ~hsBits;}
    barrier();
    native_usb_stats[10] = *hs;
}
Region gSmmu;
// QcomDwc3.cpp:345-417. Apple's controller driver does no cache maintenance: Apple's fabric is coherent. Here coherence comes from the
// SMMU's output attributes, as in Linux (dma-coherent, IOMMU_CACHE page tables): a stage 1 context with an identity map of DRAM in
// 1 GiB blocks, Normal write-back inner shareable. No IOMapper: IODMACommand hands the physical address to the core, which the identity
// map turns back into the same address. wuji: the bank the bootloader's S2CR for stream 0x40 already selects, programmed in place.
IOBufferMemoryDescriptor *gSmmuTable;
unsigned gSmmuBank, gSmmuPages;
constexpr uint32_t kCbSctlr = 0x0, kCbTcr2 = 0x10, kCbTtbr0 = 0x20, kCbTtbr1 = 0x28, kCbTcr = 0x30, kCbMair0 = 0x38, kCbMair1 = 0x3c, kCbFsr = 0x58,
    kCbTlbiAsid = 0x610, kCbTlbSync = 0x7f0, kCbTlbStatus = 0x7f4;
bool smmuIdentity(bool dry) {
    if (!mapRegion(gSmmu, kSmmu, kSmmuBytes)) return false;
    const uint32_t idr0 = gSmmu.va[0x20 / 4], idr1 = gSmmu.va[0x24 / 4];
    unsigned groups = idr0 & 255;
    if (groups > 128) groups = 128;
    const unsigned banks = idr1 & 255, pages = 1u << (((idr1 >> 28) & 7) + 1);
    WUJI_LOG("wuji xdci: smmu sCR0 %#x IDR0 %#x IDR1 %#x (%u groups, %u banks, %u global pages) sGFSR %#x\n", gSmmu.va[0], idr0, idr1,
             groups, banks, pages, gSmmu.va[0x48 / 4]);
    if ((idr1 >> 31) || !groups || banks < 2 || banks > 128 || pages > 128 || (pages + banks) * 4096u > kSmmuBytes) return false;
    // wuji: the one stream match of 0x40 and the bank its S2CR translates with (sheng: a free slot, QcomDwc3.cpp:362-371).
    unsigned slot = 0xffffffffu, matches = 0;
    uint32_t s2cr = 0;
    for (unsigned i = 0; i < groups; ++i) {
        const uint32_t smr = gSmmu.va[(0x800 + 4 * i) / 4];
        if (!(smr & 0x80000000u) || ((smr ^ kSid) & 0xffff & ~((smr >> 16) & 0x7fff))) continue;
        ++matches;
        slot = i;
        s2cr = gSmmu.va[(0xc00 + 4 * i) / 4];
    }
    if (matches != 1 || ((s2cr >> 16) & 3) != 0 || (s2cr & 255) >= banks) {
        WUJI_LOG("wuji xdci: smmu sid %#x: %u stream matches, last SMR %u S2CR %#x: not one translating match, left alone\n", kSid,
                 matches, slot, s2cr);
        return false;
    }
    const unsigned bank = s2cr & 255;
    for (unsigned i = 0; i < groups; ++i) {   // nobody else may translate with that bank
        const uint32_t smr = gSmmu.va[(0x800 + 4 * i) / 4], other = gSmmu.va[(0xc00 + 4 * i) / 4];
        if (i == slot || !(smr & 0x80000000u) || ((other >> 16) & 3) != 0 || (other & 255) != bank) continue;
        WUJI_LOG("wuji xdci: smmu bank %u is shared with SMR %u = %#x: left alone\n", bank, i, smr);
        return false;
    }
    volatile uint32_t *cb = gSmmu.va + (pages + bank) * 1024;
    const uint32_t cbar = gSmmu.va[(0x1000 + 4 * bank) / 4], cba2r = gSmmu.va[(0x1800 + 4 * bank) / 4], sctlr = cb[kCbSctlr / 4];
    WUJI_LOG("wuji xdci: smmu sid %#x: SMR %u = %#x S2CR %#x -> bank %u cbar %#x cba2r %#x sctlr %#x tcr %#x fsr %#x\n", kSid, slot,
             gSmmu.va[(0x800 + 4 * slot) / 4], s2cr, bank, cbar, cba2r, sctlr, cb[kCbTcr / 4], cb[kCbFsr / 4]);
    native_usb_stats[7] = slot | bank << 16;
    // The bank must be what the bootloader leaves on wuji: stage 1 with stage 2 bypassed, translation off (nobody's tables in use).
    if ((sctlr & 1u) || ((cbar >> 16) & 3) != 1) {
        WUJI_LOG("wuji xdci: smmu bank %u is not an unused stage 1 context (sctlr %#x cbar %#x): left alone\n", bank, sctlr, cbar);
        return false;
    }
    gSmmuBank = bank; gSmmuPages = pages;
    if (dry) return true;
    gSmmuTable = IOBufferMemoryDescriptor::withOptions((IOOptionBits)kIODirectionInOut | (IOOptionBits)kIOMemoryPhysicallyContiguous, 4096, 4096);
    if (!gSmmuTable || gSmmuTable->prepare() != kIOReturnSuccess) return false;
    uint64_t *table = static_cast<uint64_t *>(gSmmuTable->getBytesNoCopy());
    bzero(table, 4096);
    // T0SZ 28: 64 GiB, the walk starts at level 1. Blocks: AF, inner shareable, AP unprivileged read/write, attribute 0. Below 2 GiB
    // there is no DRAM, and a stray access should fault.
    // wuji: not unrolled, or clang keeps the 62 descriptors as __TEXT,__literal16 constants (496 bytes of the full __TEXT).
#pragma clang loop unroll(disable) vectorize(disable)
    for (uint64_t i = 2; i < 64; ++i) table[i] = i << 30 | 1ull << 10 | 3ull << 8 | 1ull << 6 | 1ull;
    for (uintptr_t at = reinterpret_cast<uintptr_t>(table); at < reinterpret_cast<uintptr_t>(table) + 4096; at += 64) __asm__ volatile("dc cvac, %0" :: "r"(at) : "memory");
    barrier();
    const uint64_t tablePa = gSmmuTable->getPhysicalSegment(0, nullptr, 0);
    next(kWhatBank, kSmmu + (uint64_t)(pages + bank) * 4096, 200);
    gSmmu.va[(0x1800 + 4 * bank) / 4] = 1;                                      // CBA2R: AArch64
    gSmmu.va[(0x1000 + 4 * bank) / 4] = 1u << 16 | 0xfu << 12 | 3u << 8;        // CBAR: stage 1 with stage 2 bypass
    cb[kCbTcr2 / 4] = 2u | 7u << 15;                                            // 40-bit output, upstream sign extension
    cb[kCbTcr / 4] = 28u | 1u << 8 | 1u << 10 | 3u << 12 | 1u << 23;            // walks cacheable inner shareable, 4 KiB, no TTBR1
    cb[kCbTtbr0 / 4] = (uint32_t)tablePa; cb[kCbTtbr0 / 4 + 1] = (uint32_t)(tablePa >> 32);
    cb[kCbTtbr1 / 4] = 0; cb[kCbTtbr1 / 4 + 1] = 0;
    cb[kCbMair0 / 4] = 0xff; cb[kCbMair1 / 4] = 0;                              // attribute 0: Normal write-back
    barrier();
    cb[kCbTlbiAsid / 4] = 0;
    cb[kCbTlbSync / 4] = 0;
    barrier();
    for (unsigned i = 0; i < 1000 && (cb[kCbTlbStatus / 4] & 1u); ++i) IODelay(10);
    cb[kCbFsr / 4] = cb[kCbFsr / 4];
    cb[kCbSctlr / 4] = 1u | 1u << 1 | 1u << 2 | 1u << 5 | 1u << 12;             // M, TRE, AFE, CFRE, ASIDPNE
    barrier();
    const uint64_t ttbr = cb[kCbTtbr0 / 4] | (uint64_t)cb[kCbTtbr0 / 4 + 1] << 32;
    const bool ok = (cb[kCbSctlr / 4] & 1u) && ttbr == tablePa && (gSmmu.va[(0xc00 + 4 * slot) / 4] & 255) == bank &&
                    gSmmu.va[(0x800 + 4 * slot) / 4] & 0x80000000u;
    WUJI_LOG("wuji xdci: smmu bank %u: table %#llx, readback sctlr %#x ttbr0 %#llx cbar %#x tcr %#x fsr %#x: %s\n", bank, tablePa,
             cb[kCbSctlr / 4], ttbr, gSmmu.va[(0x1000 + 4 * bank) / 4], cb[kCbTcr / 4], cb[kCbFsr / 4], ok ? kIdentityOn : kRefused);
    if (!ok) {   // the bootloader's pass-through back, as it was
        cb[kCbSctlr / 4] = sctlr;
        gSmmu.va[(0x1000 + 4 * bank) / 4] = cbar;
        gSmmu.va[(0x1800 + 4 * bank) / 4] = cba2r;
        barrier();
    }
    return ok;
}
}  // namespace

// QcomDwc3.cpp:420-481, verbatim but for the weak imports: a controller's provider, a register window and the core interrupt, in the
// IOService terms IOFilterInterruptEventSource uses. wuji has the device nub only.
class QcomDwc3Nub;
static QcomDwc3Nub *volatile gActiveNub;
static bool gLineAttached;
class QcomDwc3Nub : public IOService {
    OSDeclareDefaultStructors(QcomDwc3Nub)
    IOInterruptAction action = nullptr;
    OSObject *target = nullptr;
    void *refcon = nullptr;
    bool enabled = false;
    static void primary(void *) {
        QcomDwc3Nub *self = gActiveNub;
        native_usb_stats[11] = native_usb_stats[11] + 1;
        if (self && self->action) self->action(self->target, self->refcon, self, 0);
    }
    void unmask() {if (gActiveNub == this && armcpu_spi_mask) armcpu_spi_mask(kIrq, !enabled);}
public:
    static void route(QcomDwc3Nub *nub) {
        if (armcpu_spi_mask) armcpu_spi_mask(kIrq, true);
        gActiveNub = nub;
        __asm__ volatile("dmb ish" ::: "memory");
        if (nub) nub->unmask();
    }
    IOReturn getInterruptType(int source, int *type) override {
        if (source != 0 || !type) return kIOReturnNoInterrupt;
        *type = kIOInterruptTypeLevel;
        return kIOReturnSuccess;
    }
    IOReturn registerInterrupt(int source, OSObject *owner, IOInterruptAction handler, void *context) override {
        if (source != 0 || !handler) return kIOReturnNoInterrupt;
        if (action) return kIOReturnNoResources;
        target = owner; refcon = context; action = handler; enabled = false;
        __asm__ volatile("dmb ish" ::: "memory");
        if (!gLineAttached) {
            const int rc = armcpu_spi_attach ? armcpu_spi_attach(kIrq, false, primary, nullptr, nullptr, nullptr) : (int)kIOReturnUnsupported;
            WUJI_LOG("wuji xdci: interrupt %u %s (%#x)\n", kIrq, rc == kIOReturnSuccess ? kAttached : kNotAttached, (unsigned)rc);
            if (rc != kIOReturnSuccess) {action = nullptr; return kIOReturnNoResources;}
            gLineAttached = true;
        }
        unmask();
        return kIOReturnSuccess;
    }
    IOReturn unregisterInterrupt(int source) override {
        if (source != 0) return kIOReturnNoInterrupt;
        enabled = false;
        unmask();
        action = nullptr; target = nullptr; refcon = nullptr;
        return kIOReturnSuccess;
    }
    IOReturn enableInterrupt(int source) override {
        if (source != 0) return kIOReturnNoInterrupt;
        enabled = true;
        unmask();
        return kIOReturnSuccess;
    }
    IOReturn disableInterrupt(int source) override {
        if (source != 0) return kIOReturnNoInterrupt;
        enabled = false;
        unmask();
        return kIOReturnSuccess;
    }
};
OSDefineMetaClassAndStructors(QcomDwc3Nub, IOService)

// QcomDwc3.cpp:483-549, verbatim. Whether the device stack may have the core: always on wuji (no host role).
static volatile bool gDeviceStackAllowed = true;
class QcomDwc3Xdci : public AppleUSBXDCI {
    OSDeclareDefaultStructors(QcomDwc3Xdci)
    uint32_t read(uint32_t offset) {return (*reinterpret_cast<volatile uint32_t **>(reinterpret_cast<uint8_t *>(this) + 0x450))[offset / 4];}
    void write(uint32_t offset, uint32_t value) {(*reinterpret_cast<volatile uint32_t **>(reinterpret_cast<uint8_t *>(this) + 0x450))[offset / 4] = value; barrier();}
public:
    bool start(IOService *provider) override {
        uint8_t *self = reinterpret_cast<uint8_t *>(this);
        IOMemoryMap *map = provider->mapDeviceMemoryWithIndex(0, kIOMapInhibitCache);
        if (!map) return false;
        *reinterpret_cast<IOMemoryMap **>(self + 0x448) = map;
        *reinterpret_cast<uint64_t *>(self + 0x450) = map->getVirtualAddress();
        return AppleUSBXDCI::start(provider);
    }
    // True keeps the family's already selected configuration list (IOUSBDeviceController builds it when this is false): Apple's SoC
    // classes answer from their IOPort transport object, and this class has none. The USB 3 descriptors follow the speed instead.
    bool XDCI_KEEP_CONFIGURATIONS() override {return false;}
    bool XDCI_TRANSPORT_ACTIVE() override {return true;}
    // The power the family asks for at each change, including when configd's description starts the stack.
    uint32_t XDCI_DESIRED_POWER() override {return gDeviceStackAllowed ? AppleUSBXDCI::XDCI_DESIRED_POWER() : 0;}
    IOReturn XDCI_POWER_ON() override {
        native_usb_stats[12] = native_usb_stats[12] + 1;
        vbusOverride(true);
        native_usb_stats[15] = read(0x70c);
        return kIOReturnSuccess;
    }
    IOReturn XDCI_POWER_OFF() override {
        native_usb_stats[13] = native_usb_stats[13] + 1;
        vbusOverride(false);
        return kIOReturnSuccess;
    }
    // One event buffer and interrupter; the Linux driver has one as well. The scale and the periodic count are read in the reset.
    void XDCI_PARAMETERS() override {
        uint32_t *fields = reinterpret_cast<uint32_t *>(reinterpret_cast<uint8_t *>(this) + 0x2628);
        fields[0] = 1; fields[1] = 0; fields[2] = 4; fields[3] = 4;
    }
    IOReturn XDCI_CONTROLLER_RESET() override {
        const IOReturn result = AppleUSBXDCI::XDCI_CONTROLLER_RESET();
        native_usb_stats[14] = (uint32_t)result;
        if (result != kIOReturnSuccess) return result;
        uint32_t *fields = reinterpret_cast<uint32_t *>(reinterpret_cast<uint8_t *>(this) + 0x2628);
        // dwc3_core_setup_global_control keeps the power down scale the hardware resets to when there is no suspend clock.
        const uint32_t gctl = read(0x110);
        fields[1] = gctl >> 19;
        write(0x110, (gctl & ~(3u << 12)) | 2u << 12);
        // dwc3_gadget_setup_nump: RAM2 bytes less 24 for the event overhead and 16 per setup, in 1 KiB packets, at most 16.
        const uint32_t hw0 = read(0x140), hw6 = read(0x158), hw7 = read(0x15c);
        const uint32_t mdwidth = ((hw0 >> 8) & 0xffu) | ((hw6 >> 8) & 3u) << 8;
        const uint32_t ram2 = hw7 >> 16;
        uint32_t nump = ram2 * mdwidth / 8 > 40 ? (ram2 * mdwidth / 8 - 40) / 1024 : 1;
        fields[2] = nump > 16 ? 16 : nump ? nump : 1;
        native_usb_stats[2] = hw0; native_usb_stats[3] = read(0x14c); native_usb_stats[4] = hw7;
        // snps,dis_u2_susphy_quirk, snps,dis_enblslpm_quirk (wuji's devicetree has the first; WujiUsbDwc3.c clears both as well).
        write(0x200, read(0x200) & ~(1u << 6 | 1u << 8));
        write(0x2c0, read(0x2c0) & ~(1u << 17));
        if (!gSuperSpeed) write(0x700, read(0x700) & ~7u);   // High speed
        native_usb_stats[16] = read(0x700); native_usb_stats[17] = read(0x110); native_usb_stats[18] = read(0x200);
        return result;
    }
    // Bandwidth accounting of Apple's fabric: nothing to vote for on this SoC.
    // The family's power states: 4 starts the bus (the cable-connected path of Apple's SoC classes), 0 takes it off.
    IOReturn cable(bool connected) {return changePowerStateTo(connected ? 4 : 0);}
    uint32_t XDCI_PERIODIC_USAGE() override {return *reinterpret_cast<uint32_t *>(reinterpret_cast<uint8_t *>(this) + 0x58c) != 0;}
    void XDCI_PERIODIC_SET(uint32_t) override {}
};
OSDefineMetaClassAndStructors(QcomDwc3Xdci, AppleUSBXDCI)

namespace {
// In place of QcomDwc3.cpp:576-605 (bringUp): the state `fastboot boot` leaves, checked, never made. Returns true when Apple's driver
// may have the controller (dry: after the checks, with nothing written).
bool inheritUp(bool dry, bool utmi) {
    stage(1);
    next(kWhatGcc, kGccUsb, 1200);
    if (!mapRegion(gGcc, kGccUsb, 0x1000)) {stage(-1); return false;}
    // WujiUsb.cpp survey(): pandora_usb.c pu_clk's five branches (core 0x018, iface 0x090, aggr 0x094, utmi 0x02c, sleep 0x028), BCR 0,
    // GDSCR 4 (PWR_ON 31), CFG_GDSCR 8 (POWER_UP_COMPLETE 16).
    const uint32_t core = gGcc.va[0x018 / 4], iface = gGcc.va[0x090 / 4], aggr = gGcc.va[0x094 / 4], utmiClk = gGcc.va[0x02c / 4],
                   sleep = gGcc.va[0x028 / 4], bcr = gGcc.va[0x000 / 4], gdscr = gGcc.va[0x004 / 4], cfg = gGcc.va[0x008 / 4];
    native_usb_stats[5] = gdscr; native_usb_stats[6] = cfg;
    WUJI_LOG("wuji xdci: clocks core %08x iface %08x aggr %08x utmi %08x sleep %08x; BCR %08x GDSCR %08x CFG_GDSCR %08x\n", core, iface,
             aggr, utmiClk, sleep, bcr, gdscr, cfg);
    if ((core & kClkOff) || (iface & kClkOff) || !(gdscr & (1u << 31)) || !(cfg & (1u << 16)) || (bcr & 1u)) {
        WUJI_LOG("wuji xdci: not the inherited state (clock off, power domain off or reset held): the full power-up (GDSC, clocks, "
                 "eUSB2 PHY, repeater) is not in this milestone\n");
        stage(-2);
        return false;
    }
    stage(2);
    next(kWhatWindow, kAppleWindow, 1200);
    if (!mapRegion(gWindow, kAppleWindow, 0x1000)) {stage(-1); return false;}
    volatile uint32_t *w = gWindow.va;
    const uint32_t id = w[0x120 / 4];
    native_usb_stats[1] = id;
    WUJI_LOG("wuji xdci: dwc3: GSNPSID %08x GCTL %08x GSTS %08x GUSB2PHYCFG %08x GUSB3PIPECTL %08x DCFG %08x DCTL %08x DSTS %08x "
             "GEVNT %08x:%08x size %08x count %08x HWPARAMS0 %08x\n", id, w[0x110 / 4], w[0x118 / 4], w[0x200 / 4], w[0x2c0 / 4],
             w[0x700 / 4], w[0x704 / 4], w[0x70c / 4], w[0x404 / 4], w[0x400 / 4], w[0x408 / 4], w[0x40c / 4], w[0x140 / 4]);
    // QcomDwc3.cpp:602: DWC_usb3, DWC_usb31 or DWC_usb32 (wuji: DWC_usb31, 0x3331xxxx).
    if ((id & 0xffff0000u) != 0x55330000u && (id & 0xffff0000u) != 0x33310000u && (id & 0xffff0000u) != 0x33320000u) {stage(-3); return false;}
    stage(3);
    next(kWhatScratch, kQscratch, 200);
    if (!mapRegion(gScratch, kQscratch & ~0xfffull, 0x1000)) {stage(-1); return false;}   // QcomDwc3.cpp:579-580
    gScratch.va += (kQscratch & 0xfff) / 4;
    WUJI_LOG("wuji xdci: qscratch GENERAL_CFG %08x HS_PHY_CTRL %08x SS_PHY_CTRL %08x\n", gScratch.va[0x08 / 4], gScratch.va[0x10 / 4],
             gScratch.va[0x30 / 4]);
    // Before the SMMU bank changes, no DMA in flight: Linux dwc3_gadget_run_stop(false) / WujiUsbCdc.c's halt. A core ABL left running
    // stops writing its event buffer before Apple's reset takes it (DCTL.RUN_STOP 31, DSTS.DEVCTRLHLT 22).
    if (!dry && (w[0x704 / 4] & 0x80000000u)) {
        w[0x704 / 4] = w[0x704 / 4] & ~0x80000000u;
        barrier();
        const bool halted = waitBits(w + 0x70c / 4, 1u << 22, 1u << 22, 100);
        WUJI_LOG("wuji xdci: core was running: halt %s (DSTS %08x)\n", halted ? kDone : kTimedOut, w[0x70c / 4]);
    }
    stage(4);
    next(kWhatSmmu, kSmmu, 200);
    if (!smmuIdentity(dry)) {stage(-5); return false;}
    stage(5);
    if (dry) {
        WUJI_LOG("wuji xdci: dry run (WUJI_F_XDCI_DRY): inherited state usable, SMMU bank %u planned, nothing written\n", gSmmuBank);
        return true;
    }
    if (utmi) {
        selectUtmiClock();
        WUJI_LOG("wuji xdci: UTMI clock as PIPE clock: GENERAL_CFG %08x\n", gScratch.va[0x08 / 4]);
    }
    stage(9);
    return true;
}
}  // namespace
static QcomDwc3Xdci *gController;
static QcomDwc3Nub *gDeviceNub;

extern "C" bool wuji_qcom_dwc3_inherit(bool dry, bool utmi) {return inheritUp(dry, utmi);}

// QcomDwc3.cpp:846-893, without the role thread, UCSI and the host: publish the provider and start the controller, then QcomDwc3.cpp:
// 732-735 (enterRole for the device): a USB host on the cable, lockdownd's launch event, and the family goes on the bus when configd's
// description arrives.
extern "C" void wuji_qcom_dwc3_publish(void) {
    do {
        const uint8_t zeroByte = 0;                       // sheng: OSData::withBytes("\0\0\0\0", 1), without the __TEXT literal
        OSData *zero = OSData::withBytes(&zeroByte, 1);
        QcomDwc3Nub *nub = OSTypeAlloc(QcomDwc3Nub);
        IOService *platform = IOService::getPlatform();
        IODeviceMemory *range = IODeviceMemory::withRange(kAppleWindow, 0x1000);
        OSArray *ranges = range ? OSArray::withObjects((const OSObject **)&range, 1) : nullptr;
        if (!nub || !nub->init() || !ranges || !zero) {stage(-12); break;}
        nub->setDeviceMemory(ranges);
        nub->setName(kNubName);
        nub->setProperty(kBusNumber, zero);
        nub->setProperty(kConfigurationString, (void *)kStandardMuxOnly, sizeof kStandardMuxOnly);
        // snps,dis-u1-entry-quirk, snps,dis-u2-entry-quirk.
        nub->setProperty(kU1Disable, true);
        nub->setProperty(kU2Disable, true);
        if (!nub->attach(platform)) {stage(-13); break;}
        nub->registerService();
        OSSafeReleaseNULL(ranges); OSSafeReleaseNULL(range); OSSafeReleaseNULL(zero);
        stage(10);
        QcomDwc3Xdci *controller = OSTypeAlloc(QcomDwc3Xdci);
        if (!controller || !controller->init()) {stage(-14); break;}
        if (!controller->attach(nub)) {stage(-15); break;}
        const bool started = controller->start(nub);
        native_usb_stats[19] = started;
        if (!started) {stage(-16); break;}
        stage(11);
        gController = controller;
        gDeviceNub = nub;
        QcomDwc3Nub::route(nub);
        IOService::getResourceService()->setProperty(kCableType, kUsbHost);
        native_usb_stats[20] = (uint32_t)gController->cable(true);
        stage(12);
    } while (false);
    WUJI_LOG("wuji xdci: publish: stage %d, start %u, power request %#x, reset %#x DCFG %08x GCTL %08x GUSB2PHYCFG %08x\n",
             (int)native_usb_stats[0], native_usb_stats[19], native_usb_stats[20], native_usb_stats[14], native_usb_stats[16],
             native_usb_stats[17], native_usb_stats[18]);
}

// QcomDwc3.cpp:826-845 (qcom_dwc3_diag without the cycle), bounded: what the core and the SMMU see while the system stack runs, every
// 5 s for 5 minutes, logged.
extern "C" void wuji_qcom_dwc3_monitor(void) {
    volatile uint32_t *w = gWindow.va;
    if (!w || !gSmmu.va) return;
    const uint32_t pages = gSmmuPages, bank = gSmmuBank;
    for (uint32_t tick = 0; tick < 60; ++tick) {
        native_usb_stats[22] = w[0x100 / 4]; native_usb_stats[23] = w[0x104 / 4]; native_usb_stats[24] = w[0x11c / 4];
        native_usb_stats[25] = gSmmu.va[0x48 / 4];
        native_usb_stats[26] = w[0x70c / 4]; native_usb_stats[27] = w[0x720 / 4]; native_usb_stats[28] = w[0x40c / 4];
        native_usb_stats[29] = w[0x80c / 4]; native_usb_stats[30] = gSmmu.va[(pages + bank) * 1024 + 0x58 / 4]; native_usb_stats[31] = w[0x408 / 4];
        WUJI_LOG("wuji xdci: %us irq %u on %u off %u DSTS %08x DCTL %08x DALEPENA %08x evcount %08x evsize %08x ep0 %08x bus %08x/%08x "
                 "sGFSR %08x bank FSR %08x\n", tick * 5, native_usb_stats[11], native_usb_stats[12], native_usb_stats[13],
                 native_usb_stats[26], w[0x704 / 4], native_usb_stats[27], native_usb_stats[28], native_usb_stats[31], native_usb_stats[29],
                 native_usb_stats[22], native_usb_stats[23], native_usb_stats[25], native_usb_stats[30]);
        IOSleep(5000);
    }
}
