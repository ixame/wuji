// SPDX-License-Identifier: BSD-2-Clause-Patent
// Panel brightness for wuji (Lenovo Y700 TB324ZC, SM8850): the panel is the Tianma RM693A0 AMOLED in DSI command mode
// (msm_drm.dsi_display0=qcom,mdss_dsi_wuji_rm693a0_tianma_dvt2_cmd), brightness through the DCS command 0x51 (bl_ctrl_dcs,
// bl-max-level 0xfff, bl-inverted-dbv: high byte first), sent by the DSI0 controller (mdss_dsi0 at 0x9ac0000) the boot loader left on.
//
// Two parts taken over:
//   - the DCS write: UniXNU-pudding's pudding_power_services.cpp pudding_dsi_send_bl (Xiaomi 17, the same SoC and DSI0 address),
//     its register sequence unchanged;
//   - the service CoreBrightness drives: UniXNU-sheng's AppleARMBacklight.cpp (ShengBacklight) and BacklightProbe.cpp: boot argument
//     backlight=1 starts it (wuji's board default, taken when absent), backlight-control=0 publishes it without backlight-control and
//     the AppleARMBacklight metaclass answer; IODisplayParameters with BrightnessMilliNits, the marketing table and calibration,
//     brightness-nits (iPadOS 27) or brightness + FadePeriod, requests handed to the work loop by a timer, fades stepped every 16 ms;
//     native_backlight_stats in sheng's layout, so BootLog.c's L rows show this service. Without its KTZ8866
//     I2C engines, the lid and the system sleep/wake handling (wuji has no platform sleep yet).
// The DSI0 command FIFO is one engine: this file owns it and its lock. WujiDisplayStandby.cpp (disp-standby=2, panel sleep-in on the
// display's standby hooks) sends its DCS commands through wuji_backlight_fifo_send and closes the panel gate around the sleep: a
// brightness asked for while the panel sleeps is kept and written by the wake.
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include "WujiLog.h"
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOPlatformExpert.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSSymbol.h>
#include <pexpert/pexpert.h>
#include <sys/proc.h>

// sheng's layout (AppleARMBacklight.cpp), read by BootLog.c's L rows. [0] stage (1 mapped, 2 work loop up, 3 published, 4 published as
// AppleARMBacklight, negative: the step that failed), [1] brightness requests, [2] last level written, [3] "a": DSI0 CTRL at start,
// [4] "b": longest wait for CMD_DMA_DONE so far (microseconds, bound 50 ms), [5] transfer errors (timeouts),
// [6] "irq": DSI0 INT_CTRL after the last failed transfer, [7] "ea": DSI0 COMMAND_MODE_DMA_CTRL at start, [8] "eb": brightness writes
// kept while the panel slept, [9] last error (setup step), [10]/[11] interrupts (none: polled), [12] interrupt mode (0 polling),
// [13] transfer timeouts, [14] packets sent for the panel standby (WujiDisplayStandby.cpp), [15] transfers done.
// sheng's native_backlight_request[6] (goal, fade, timer runs) is left out: the kernel's __DATA is full; the L row prints -1 for it.
extern "C" {volatile int32_t native_backlight_stats[16];}

namespace {
constexpr uint64_t kDsi0 = 0x9ac0000;
// The range CoreBrightness works in (sheng's: the panel's luminance has not been measured, so these set the slider's scale).
constexpr uint32_t kMinNits = 2, kMidNits = 140, kMaxNits = 500;
// DT: bl-max-level 0xfff, brightness-default-level 0x393.
constexpr uint32_t kMaxLevel = 0xfff, kDefaultLevel = 0x393, kStepMs = 16;

// Every string kept out of the kernel's full __TEXT (WujiLog.h): DC("text") is a constant in __DATA_CONST.
#define DC(literal) ([]() -> const char * { \
    static const char wuji_backlight_text[] __attribute__((section("__DATA_CONST,__const"))) = literal; \
    return wuji_backlight_text; \
}())

// DSI0, mapped once and never unmapped (its IOMemoryMap is kept by not releasing it: no global for it, the kernel's __DATA is full).
volatile uint32_t *gDsi;
bool gCmdMode;
volatile uint64_t gRequest;
// Set by a timed-out DCS write: the steps of the fade that follow are skipped (each would busy-wait the 50 ms bound again on the work
// loop) until the next brightness request; the last step of a fade is still tried, so a fade's goal is never silently dropped.
bool gStalled;
// The DSI0 command FIFO lock (allocated at start, never freed) and the panel gate under it: while the panel sleeps (WujiDisplayStandby.cpp,
// bit 30) a brightness write is kept (bit 31, the level in bits 11:0) instead of sent.
IOLock *gFifo;
uint32_t gGate;
constexpr uint32_t kGateAsleep = 1u << 30, kGateKept = 1u << 31;

uint32_t rd(uint32_t reg) {return gDsi[reg / 4];}
void wr(uint32_t reg, uint32_t value) {gDsi[reg / 4] = value; __asm__ volatile("dsb sy" ::: "memory");}

// pudding_dsi_send_bl's register sequence: the given words into the TPG command DMA FIFO (an even count: the FIFO takes whole pairs of
// words, downstream dsi_ctrl_hw_cmn_kickoff_fifo_command), DMA_CMD_LENGTH bytes, LOW_POWER (COMMAND_MODE_DMA_CTRL bit 26) on request,
// triggered by software, done when the interrupt status shows CMD_DMA_DONE (bounded at 50 ms). Caller holds gFifo.
bool fifoKick(const uint32_t *words, unsigned count, uint32_t bytes, bool lowPower) {
    wr(0x110u, (rd(0x110u) & 0xeeffffffu) | 1u);
    wr(0x15cu, 0x30006u);
    for (unsigned i = 0; i < count; i++) wr(0x17cu, words[i]);
    wr(0x3cu, (rd(0x3cu) & 0x2bffffffu) | 0x10000000u | (lowPower ? 1u << 26 : 0u));
    wr(0x390u, rd(0x390u) & ~2u);
    wr(0x4cu, bytes);
    wr(0x90u, 1u);
    bool done = false;
    int i = 0;
    for (; i < 50000; i++) {
        if (rd(0x110u) & 1u) {done = true; break;}
        IODelay(1);
    }
    wr(0x15cu, 0u);
    wr(0x1ecu, 1u);
    IODelay(1);
    wr(0x1ecu, 0u);
    if (done) wr(0x110u, (rd(0x110u) & 0xeeffffffu) | 1u);
    if (i > native_backlight_stats[4]) native_backlight_stats[4] = i;
    if (done) {
        native_backlight_stats[15] = native_backlight_stats[15] + 1;
    } else {
        native_backlight_stats[5] = native_backlight_stats[5] + 1;
        native_backlight_stats[6] = (int32_t)rd(0x110u);
        native_backlight_stats[13] = native_backlight_stats[13] + 1;
    }
    return done;
}

// DSI0 command DMA using the same packed DCS words as FIFO. The device
// address comes from the display domain. All callers hold gFifo.
using PacketWrite = bool (*)(const uint32_t *, uint32_t);
PacketWrite fillPacket;
uint32_t commandAddress;
unsigned dmaLevels;
enum class DmaResult { skipped, complete, timeout };
DmaResult commandKick(const uint32_t *words, uint32_t bytes) {
    if (!fillPacket || !commandAddress || (bytes != 4 && bytes != 8) ||
        (rd(0x15cu) & 0x30000u) || !fillPacket(words, 2)) return DmaResult::skipped;
    for (unsigned i = 0; i < 400 && (rd(0x8u) & 4u); ++i) IODelay(50);
    if (rd(0x8u) & 4u) return DmaResult::skipped;
    const uint32_t savedCtrl = rd(0x3cu), savedBase = rd(0x48u), savedLen = rd(0x4cu);
    wr(0x110u, (rd(0x110u) & 0xeeffffffu) | 1u);
    if (rd(0x110u) & 1u) return DmaResult::skipped;
    wr(0x3cu, (savedCtrl & 0x2bffffffu) | 0x10000000u);
    wr(0x48u, commandAddress);
    wr(0x4cu, bytes);
    wr(0x90u, 1u);
    unsigned n = 0;
    while (n++ < 5000 && !(rd(0x110u) & 1u)) IODelay(10);
    const bool done = (rd(0x110u) & 1u) != 0;
    if (done) wr(0x110u, (rd(0x110u) & 0xeeffffffu) | 1u);
    wr(0x48u, savedBase);
    wr(0x4cu, savedLen);
    wr(0x3cu, savedCtrl);
    if (!done) {
        fillPacket = nullptr;
        commandAddress = 0;
        WUJI_LOG("wuji dsi: DMA timeout, disabling command DMA\n");
        return DmaResult::timeout;
    }
    return DmaResult::complete;
}

// pudding_dsi_send_bl: DCS long write (0x39, word count 3) of 0x51, high byte, low byte. Called only from the work loop.
bool sendLevel(uint32_t level, bool last) {
    if (!gDsi || !gCmdMode || !gFifo) return false;
    if (gStalled && !last) return false;
    if (level > kMaxLevel) level = kMaxLevel;
    IOLockLock(gFifo);
    if (gGate & kGateAsleep) {   // the panel sleeps: the wake writes the newest level kept here
        gGate = kGateAsleep | kGateKept | level;
        native_backlight_stats[8] = native_backlight_stats[8] + 1;
        IOLockUnlock(gFifo);
        return true;
    }
    const uint32_t words[2] = {0xc0390003u, 0xff000000u | ((level & 0xffu) << 16) | (((level >> 8) & 0xffu) << 8) | 0x51u};
    const DmaResult result = commandKick(words, 8u);
    const bool done = result == DmaResult::skipped ? fifoKick(words, 2, 8u, false) : result == DmaResult::complete;
    if (result == DmaResult::complete) {
        native_backlight_stats[15] = native_backlight_stats[15] + 1;
        if (++dmaLevels <= 3) WUJI_LOG("wuji dsi: brightness DMA done %u\n", dmaLevels);
    } else if (result == DmaResult::timeout) {
        native_backlight_stats[5] = native_backlight_stats[5] + 1;
    }
    IOLockUnlock(gFifo);
    gStalled = !done;
    if (done) native_backlight_stats[2] = (int32_t)level;
    if (native_backlight_stats[15] <= 8 || !done)
        WUJI_LOG("wuji backlight: dcs 51 level 0x%x %s\n", level, done ? DC("ok") : DC("timed out"));
    return done;
}
}  // namespace

class WujiBacklight : public IOService {
    OSDeclareDefaultStructors(WujiBacklight)
    IOWorkLoop *loop = nullptr;
    IOTimerEventSource *fade = nullptr, *request = nullptr;
    // Set in startBacklight (the allocation is zeroed): default member initializers would put their 8-byte pairs in __TEXT,__literal8.
    uint32_t level, from, to;
    uint64_t start, period;

    static uint64_t now() {return mach_absolute_time();}
    void setLevel(uint32_t value, bool last) {(void)sendLevel(value, last);}

    static void requestFired(OSObject *owner, IOTimerEventSource *) {
        WujiBacklight *self = static_cast<WujiBacklight *>(owner);   // see impersonate()
        if (!self) return;
        const uint64_t pending = __atomic_exchange_n(&gRequest, 0ull, __ATOMIC_ACQUIRE);
        gStalled = false;   // a new request tries the DSI again after a timeout
        if (pending >> 63) self->beginFade((uint32_t)(pending >> 16) & 0xffff, (uint32_t)pending & 0xffff);
    }
    static void fadeStep(OSObject *owner, IOTimerEventSource *sender) {
        WujiBacklight *self = static_cast<WujiBacklight *>(owner);
        if (!self) return;
        const uint64_t elapsed = now() - self->start;
        uint32_t next = self->to;
        if (elapsed < self->period)
            next = (uint32_t)((int64_t)self->from + ((int64_t)self->to - (int64_t)self->from) * (int64_t)elapsed / (int64_t)self->period);
        if (next != self->level) {self->setLevel(next, next == self->to); self->level = next;}
        if (next != self->to) sender->setTimeoutMS(kStepMs);
    }
    void beginFade(uint32_t goal, uint32_t milliseconds) {
        fade->cancelTimeout();
        from = level;
        to = goal;
        start = now();
        nanoseconds_to_absolutetime((uint64_t)milliseconds * NSEC_PER_MSEC, &period);
        fadeStep(this, fade);
    }
    static OSDictionary *range(uint32_t min, uint32_t max, uint32_t value) {
        OSDictionary *dictionary = OSDictionary::withCapacity(3);
        OSNumber *numbers[3] = {OSNumber::withNumber(min, 32), OSNumber::withNumber(max, 32), OSNumber::withNumber(value, 32)};
        if (dictionary && numbers[0] && numbers[1] && numbers[2]) {
            dictionary->setObject(DC("min"), numbers[0]);
            dictionary->setObject(DC("max"), numbers[1]);
            dictionary->setObject(DC("value"), numbers[2]);
        } else {
            OSSafeReleaseNULL(dictionary);
        }
        for (OSNumber *number : numbers) OSSafeReleaseNULL(number);
        return dictionary;
    }
    void publish(uint32_t value) {
        OSDictionary *brightness = range(0, kMaxLevel, value);
        OSDictionary *milliNits = range(kMinNits * 1000u, kMaxNits * 1000u, (uint32_t)((uint64_t)value * kMaxNits * 1000u / kMaxLevel));
        OSDictionary *parameters = OSDictionary::withCapacity(2);
        if (brightness && milliNits && parameters) {
            parameters->setObject(DC("brightness"), brightness);
            parameters->setObject(DC("BrightnessMilliNits"), milliNits);
            setProperty(DC("IODisplayParameters"), parameters);
        }
        OSSafeReleaseNULL(brightness); OSSafeReleaseNULL(milliNits); OSSafeReleaseNULL(parameters);
    }
    void setNumber(const char *key, uint32_t value) {
        if (OSNumber *number = OSNumber::withNumber(value, 32)) {
            setProperty(key, number);
            number->release();
        }
    }
    // As ShengBacklight::publishCalibration.
    void publishCalibration() {
        static const int32_t table[3] __attribute__((section("__DATA_CONST,__const"))) =
            {(int32_t)(kMinNits << 16), (int32_t)(kMidNits << 16), (int32_t)(kMaxNits << 16)};
        if (OSData *marketing = OSData::withBytes(table, sizeof table)) {
            setProperty(DC("backlight-marketing-table"), marketing);
            marketing->release();
        }
        if (OSData *value = OSData::withBytes(&table[2], sizeof table[2])) {
            setProperty(DC("LmaxProduct"), value);
            value->release();
        }
        setNumber(DC("LminProduct"), kMinNits);
        setNumber(DC("LmidProduct"), kMidNits);
        OSDictionary *calibration = OSDictionary::withCapacity(6);
        if (!calibration) return;
        const char *const keys[6] = {DC("lMinProduct"), DC("lMidProduct"), DC("lMaxProduct"), DC("lMinPanel"), DC("lMidPanel"), DC("lMaxPanel")};
        for (unsigned i = 0; i < 6; i++) {
            if (OSNumber *number = OSNumber::withNumber((uint64_t)(uint32_t)table[i % 3], 32)) {
                calibration->setObject(keys[i], number);
                number->release();
            }
        }
        setProperty(DC("backlight-calibration-parameters"), calibration);
        calibration->release();
    }
    // As ShengBacklight::impersonate: getMetaClass answers AppleARMBacklight's metaclass, so CoreBrightness's conformance check and
    // backboardd's sandbox profile take this service for it.
    static inline const OSMetaClass *gAppleClass = nullptr;
    static inline bool gImpersonating = false;
    static const OSMetaClass *appleMetaClass(const OSMetaClassBase *) {return gAppleClass;}
    bool impersonate() {
        enum {kSlots = 320, kGetMetaClass = 7};
        const OSSymbol *name = OSSymbol::withCString(DC("AppleARMBacklight"));
        gAppleClass = name ? OSMetaClass::getMetaClassWithName(name) : nullptr;
        OSSafeReleaseNULL(name);
        if (!gAppleClass) return false;
#if __has_feature(ptrauth_calls)
        __atomic_store_n(&gImpersonating, true, __ATOMIC_RELEASE);
        return true;
#endif
        uintptr_t *copy = static_cast<uintptr_t *>(IOMalloc(kSlots * sizeof(uintptr_t)));
        if (!copy) return false;
        memcpy(copy, *reinterpret_cast<uintptr_t **>(this), kSlots * sizeof(uintptr_t));
        copy[kGetMetaClass] = reinterpret_cast<uintptr_t>(&appleMetaClass);
        __asm__ volatile("dmb ish" ::: "memory");
        *reinterpret_cast<uintptr_t **>(this) = copy;
        return true;
    }
    void publishFirst() {
        uint32_t control = 1;
        PE_parse_boot_argn(DC("backlight-control"), &control, sizeof control);
        if (control == 1 && impersonate()) {
            setProperty(DC("NativeSandboxGrantProcess"), DC("backboardd,WindowServer,corebrightnessd"));
            setProperty(DC("backlight-control"), true);
            const uint8_t force = 1;
            if (OSData *data = OSData::withBytes(&force, sizeof force)) {
                setProperty(DC("force-brightness-control"), data);
                data->release();
            }
        }
        const bool impersonated = control == 1 && gAppleClass;
        publishCalibration();
        publish(level);
        registerService();
        native_backlight_stats[0] = impersonated ? 4 : 3;
        WUJI_LOG("wuji backlight: published%s, dsi0 %x %s, level %x/%x\n", impersonated ? DC(" as AppleARMBacklight") : DC(""),
                 (uint32_t)native_backlight_stats[3], gCmdMode ? DC("cmd") : DC("no cmd mode"), level, kMaxLevel);
    }
    static IOReturn begin(OSObject *owner, void *, void *, void *, void *) {
        WujiBacklight *self = static_cast<WujiBacklight *>(owner);
        if (!self) return kIOReturnBadArgument;
        self->publishFirst();
        return kIOReturnSuccess;
    }
    // Which processes look at the service (CoreBrightness in backboardd should read backlight-control and IODisplayParameters, then set
    // brightness-nits): the first reads by key and process, in the kernel log, since no user-space log reaches the console.
    static void noteRead(bool all, const char *key) {
        static uint32_t reads;
        if (__atomic_add_fetch(&reads, 1, __ATOMIC_RELAXED) > 48u) return;
        char who[24];
        proc_selfname(who, sizeof(who));
        WUJI_LOG("wuji backlight: %s %s by %s\n", all ? DC("read all") : DC("read"), key ? key : DC("-"), who);
    }
public:
    using IOService::copyProperty;
    OSObject *copyProperty(const char *key) const override {
        noteRead(false, key);
        return IOService::copyProperty(key);
    }
    OSDictionary *dictionaryWithProperties(void) const override {
        noteRead(true, nullptr);
        return IOService::dictionaryWithProperties();
    }
    bool startBacklight() {
        loop = IOWorkLoop::workLoop();
        fade = IOTimerEventSource::timerEventSource(this, &WujiBacklight::fadeStep);
        request = IOTimerEventSource::timerEventSource(this, &WujiBacklight::requestFired);
        if (!loop || !fade || !request) return false;
        if (loop->addEventSource(fade) || loop->addEventSource(request)) return false;
        level = kDefaultLevel;
        to = kDefaultLevel;
        native_backlight_stats[0] = 2;
        loop->runAction(&WujiBacklight::begin, this);
        return true;
    }
    // As ShengBacklight::levelForNits: proportional, a lit panel never rounds down to off.
    static uint32_t levelForNits(int32_t fixed) {
        if (fixed <= 0) return 0;
        const uint64_t scale = (uint64_t)kMaxNits << 16;
        const uint64_t scaled = ((uint64_t)fixed * kMaxLevel + scale / 2) / scale;
        return scaled < 1 ? 1 : scaled > kMaxLevel ? kMaxLevel : (uint32_t)scaled;
    }
    IOReturn setProperties(OSObject *properties) override {
        OSDictionary *dictionary = OSDynamicCast(OSDictionary, properties);
        if (!dictionary) return kIOReturnBadArgument;
        uint32_t goal;
        uint64_t milliseconds = 0;
        if (OSNumber *nits = OSDynamicCast(OSNumber, dictionary->getObject(DC("brightness-nits")))) {
            goal = levelForNits((int32_t)nits->unsigned32BitValue());
        } else if (OSNumber *brightness = OSDynamicCast(OSNumber, dictionary->getObject(DC("brightness")))) {
            OSNumber *fadePeriod = OSDynamicCast(OSNumber, dictionary->getObject(DC("FadePeriod")));
            const int32_t requested = (int32_t)brightness->unsigned32BitValue();
            goal = requested < 0 ? 0 : (uint32_t)requested > kMaxLevel ? kMaxLevel : (uint32_t)requested;
            milliseconds = fadePeriod ? ((uint64_t)fadePeriod->unsigned32BitValue() * 1000) >> 16 : 0;
            if (milliseconds > 5000) milliseconds = 5000;
        } else {
            return kIOReturnSuccess;
        }
        native_backlight_stats[1] = native_backlight_stats[1] + 1;
        if (native_backlight_stats[1] <= 8 || (native_backlight_stats[1] % 100) == 0)
            WUJI_LOG("wuji backlight: request %d: level 0x%x over %llu ms\n", native_backlight_stats[1], goal, (unsigned long long)milliseconds);
        __atomic_store_n(&gRequest, 1ull << 63 | (uint64_t)goal << 16 | milliseconds, __ATOMIC_RELEASE);
        request->setTimeoutUS(1);
        publish(goal);
        return kIOReturnSuccess;
    }
};
#if __has_feature(ptrauth_calls)
// As sheng: OSDefineMetaClassAndStructors(WujiBacklight, IOService) with getMetaClass answering AppleARMBacklight after impersonate().
WujiBacklight::MetaClass WujiBacklight::gMetaClass;
const OSMetaClass * const WujiBacklight::metaClass = &WujiBacklight::gMetaClass;
const OSMetaClass * const WujiBacklight::superClass = &IOService::gMetaClass;
WujiBacklight::WujiBacklight(const OSMetaClass *meta) : IOService(meta) {}
WujiBacklight::~WujiBacklight() {}
const OSMetaClass *WujiBacklight::getMetaClass() const
{
    return __atomic_load_n(&gImpersonating, __ATOMIC_ACQUIRE) && gAppleClass ? gAppleClass : &gMetaClass;
}
// OSMetaClassConstructorInit(WujiBacklight, IOService, ) with the class name in __DATA_CONST instead of __TEXT,__cstring.
WujiBacklight::MetaClass::MetaClass() : OSMetaClass(DC("WujiBacklight"), WujiBacklight::superClass, sizeof(WujiBacklight)) {}
OSDefineDefaultStructors(WujiBacklight, IOService)
#else
OSDefineMetaClassAndStructors(WujiBacklight, IOService)
#endif

// LegacyDisplayProbe.cpp's late probe, with backlight=1 (as sheng's BacklightProbe.cpp): map DSI0, check it is in command mode (CTRL:
// DSI_EN and CMD_MODE_EN, as pudding), publish. backlight=1 is wuji's board default and is taken here when the argument is absent:
// this kernel's PE_parse_boot_argn does not read PE_builtin_boot_args (sheng carries that bootargs.c hunk in its own
// zzzz-sheng-ipados27-bringup.patch; neither UniXNU's iPadOS 27 series nor wuji's has it) and the command line is full. backlight=0
// on the command line leaves the service out.
extern "C" void wuji_backlight_start(void) {
    unsigned enabled = 1;
    (void)PE_parse_boot_argn(DC("backlight"), &enabled, sizeof enabled);
    if (enabled != 1 || native_backlight_stats[0]) return;
    IOLock *fifo = IOLockAlloc();
    if (!fifo) {native_backlight_stats[9] = 1; native_backlight_stats[0] = -1; return;}
    gFifo = fifo;
    IODeviceMemory *memory = IODeviceMemory::withRange(kDsi0, 0x1000);
    IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    gDsi = map ? reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress()) : nullptr;
    if (!gDsi) {native_backlight_stats[9] = 2; native_backlight_stats[0] = -1; WUJI_LOG("wuji backlight: DSI0 not mapped\n"); return;}
    const uint32_t ctrl = rd(0x04u);
    native_backlight_stats[3] = (int32_t)ctrl;
    native_backlight_stats[7] = (int32_t)rd(0x3cu);
    gCmdMode = (ctrl & 5u) == 5u;
    native_backlight_stats[0] = 1;
    WujiBacklight *backlight = OSTypeAlloc(WujiBacklight);
    if (!backlight || !backlight->init() || !backlight->attach(IOService::getPlatform()) || !backlight->startBacklight()) {
        if (backlight) backlight->release();
        native_backlight_stats[9] = 3;
        native_backlight_stats[0] = -3;
        WUJI_LOG("wuji backlight: service not started\n");
        return;
    }
    backlight->release();
}

// For WujiDisplayStandby.cpp (same archive). The panel's DCS commands go out through this file's FIFO sequence under its lock: count
// words (even, at most 2), DMA_CMD_LENGTH bytes, lowPower = LP mode. -1: DSI0 not mapped or not in command mode (the backlight did not
// start), 1: CMD_DMA_DONE, 0: timed out. Not from interrupt context (IOLock; the wait is bounded at 50 ms).
extern "C" int wuji_backlight_fifo_send(const uint32_t *words, unsigned count, uint32_t bytes, bool lowPower) {
    if (!gDsi || !gCmdMode || !gFifo || !words || !count || count > 2 || (count & 1u)) return -1;
    IOLockLock(gFifo);
    const bool done = fifoKick(words, count, bytes, lowPower);
    native_backlight_stats[14] = native_backlight_stats[14] + 1;
    IOLockUnlock(gFifo);
    return done ? 1 : 0;
}
// The panel goes to sleep: from here brightness writes are kept (under the FIFO lock, so none slips between the standby's display off
// and the gate). Returns false when the backlight did not start (no FIFO).
extern "C" bool wuji_backlight_panel_sleep(void) {
    if (!gDsi || !gCmdMode || !gFifo) return false;
    IOLockLock(gFifo);
    gGate = kGateAsleep;
    IOLockUnlock(gFifo);
    return true;
}
// The panel is awake again: brightness writes go out directly. Returns, and clears, the level kept while it slept (bit 31 set if any).
extern "C" uint32_t wuji_backlight_panel_wake(void) {
    if (!gFifo) return 0;
    IOLockLock(gFifo);
    const uint32_t kept = gGate & (kGateKept | kMaxLevel);
    gGate = 0;
    IOLockUnlock(gFifo);
    return kept;
}
// The level to light a woken panel with: the one kept while it slept, else the last one written, never 0 (the standby wrote 51 00 00
// before display off; a 0 from a fade-out would leave a woken panel dark until the next brightness request), else the DT default.
extern "C" uint32_t wuji_backlight_wake_level(void) {
    const uint32_t kept = __atomic_load_n(&gGate, __ATOMIC_ACQUIRE);
    if ((kept & kGateKept) && (kept & kMaxLevel)) return kept & kMaxLevel;
    const uint32_t last = (uint32_t)native_backlight_stats[2] & kMaxLevel;
    return last ? last : kDefaultLevel;
}
// Read-only DSI0 register for the standby's audit rows: only the registers this file already uses (CTRL 0x4, COMMAND_MODE_DMA_CTRL 0x3c,
// INT_CTRL 0x110, 0x390). ~0 when DSI0 is not mapped or the register is not one of them.
extern "C" uint32_t wuji_backlight_dsi0_read(uint32_t reg) {
    if (!gDsi || (reg != 0x4u && reg != 0x3cu && reg != 0x110u && reg != 0x390u)) return ~0u;
    return rd(reg);
}

// Use NOP first. Retain FIFO for standby sequences and on a rejected probe.
extern "C" bool wuji_backlight_dma_probe(uint32_t address, bool (*fill)(const uint32_t *, uint32_t)) {
    if (!gDsi || !gCmdMode || !gFifo || !address || !fill) return false;
    IOLockLock(gFifo);
    bool ok = false;
    if (!(gGate & kGateAsleep)) {
        const uint32_t nop[2] = {0x80050000u, 0};
        commandAddress = address;
        fillPacket = fill;
        ok = commandKick(nop, 4u) == DmaResult::complete;
        if (!ok) {commandAddress = 0; fillPacket = nullptr;}
    }
    IOLockUnlock(gFifo);
    return ok;
}
