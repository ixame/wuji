// SPDX-License-Identifier: BSD-2-Clause-Patent
// Panel brightness for wuji (Lenovo Y700 TB324ZC, SM8850): the panel is the Tianma RM693A0 AMOLED in DSI command mode
// (msm_drm.dsi_display0=qcom,mdss_dsi_wuji_rm693a0_tianma_dvt2_cmd), brightness through the DCS command 0x51 (bl_ctrl_dcs,
// bl-max-level 0xfff, bl-inverted-dbv: high byte first), sent by the DSI0 controller (mdss_dsi0 at 0x9ac0000) the boot loader left on.
//
// Two parts taken over:
//   - the DCS write: UniXNU-pudding's pudding_power_services.cpp pudding_dsi_send_bl (Xiaomi 17, the same SoC and DSI0 address),
//     its register sequence unchanged;
//   - the service CoreBrightness drives: UniXNU-sheng's AppleARMBacklight.cpp (ShengBacklight): IODisplayParameters with
//     BrightnessMilliNits, the marketing table and calibration, the AppleARMBacklight impersonation, brightness-nits (iPadOS 27) or
//     brightness + FadePeriod, requests handed to the work loop by a timer, fades stepped every 16 ms. Without its KTZ8866 I2C engines,
//     the lid and the wake handling.
// Boot argument wuji-backlight=0 leaves the service out; backlight-control=0 publishes it without backlight-control (as sheng).
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include "WujiLog.h"
#include "WujiPower.h"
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

// [0] stage (1 mapped, 2 work loop up, 3 published, 4 published as AppleARMBacklight, negative: the step that failed), [1] brightness
// requests, [2] last level written, [3] DSI0 CTRL at start, [4] DCS writes done, [5] DCS write timeouts, [6] last fade milliseconds,
// [7] longest wait for CMD_DMA_DONE so far, microseconds (the bound is 50 ms).
extern "C" {volatile int32_t wuji_backlight_stats[8];}

namespace {
constexpr uint64_t kDsi0 = 0x9ac0000;
// The range CoreBrightness works in (sheng's: the panel's luminance has not been measured, so these set the slider's scale).
constexpr uint32_t kMinNits = 2, kMidNits = 140, kMaxNits = 500;
// DT: bl-max-level 0xfff, brightness-default-level 0x393.
constexpr uint32_t kMaxLevel = 0xfff, kDefaultLevel = 0x393, kStepMs = 16;

IOMemoryMap *gMap;
volatile uint32_t *gDsi;
bool gCmdMode;
volatile uint64_t gRequest;
// Set by a timed-out DCS write: the steps of the fade that follow are skipped (each would busy-wait the 50 ms bound again on the work
// loop) until the next brightness request; the last step of a fade is still tried, so a fade's goal is never silently dropped.
bool gStalled;

uint32_t rd(uint32_t reg) {return gDsi[reg / 4];}
void wr(uint32_t reg, uint32_t value) {gDsi[reg / 4] = value; __asm__ volatile("dsb sy" ::: "memory");}

// pudding_dsi_send_bl's register sequence: the given words into the TPG command DMA FIFO (an even count: the FIFO takes whole pairs of
// words, downstream dsi_ctrl_hw_cmn_kickoff_fifo_command), DMA_CMD_LENGTH bytes, LOW_POWER (COMMAND_MODE_DMA_CTRL bit 26) on request,
// triggered by software, done when the interrupt status shows CMD_DMA_DONE (bounded at 50 ms). The waited microseconds in *waited.
// The command FIFO is one engine shared with WujiPower.cpp's DCS commands: both callers hold WujiPower's FIFO lock around it while
// that feature runs (wuji-f 0x20; wuji_power_backlight_begin/end, no-ops otherwise).
bool fifoKick(const uint32_t *words, unsigned count, uint32_t bytes, bool lowPower, int *waited) {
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
    *waited = i;
    return done;
}

// pudding_dsi_send_bl: DCS long write (0x39, word count 3) of 0x51, high byte, low byte. Called only from the work loop.
bool sendLevel(uint32_t level, bool last) {
    if (!gDsi || !gCmdMode) return false;
    if (gStalled && !last) return false;
    if (level > kMaxLevel) level = kMaxLevel;
    const int held = wuji_power_backlight_begin(level);
    if (held < 0) return true;   // the panel is off: WujiPower.cpp keeps the level and writes it when the panel comes back
    const uint32_t words[2] = {0xc0390003u, 0xff000000u | ((level & 0xffu) << 16) | (((level >> 8) & 0xffu) << 8) | 0x51u};
    int waited = 0;
    const bool done = fifoKick(words, 2, 8u, false, &waited);
    wuji_power_backlight_end(held);
    gStalled = !done;
    if (waited > wuji_backlight_stats[7]) wuji_backlight_stats[7] = waited;
    if (done) {
        wuji_backlight_stats[2] = (int32_t)level;
        wuji_backlight_stats[4] = wuji_backlight_stats[4] + 1;
    } else {
        wuji_backlight_stats[5] = wuji_backlight_stats[5] + 1;
    }
    if (wuji_backlight_stats[4] <= 8 || !done) WUJI_LOG("wuji backlight: dcs 51 level 0x%x %s\n", level, done ? "ok" : "timed out");
    return done;
}
}  // namespace

class WujiBacklight : public IOService {
    OSDeclareDefaultStructors(WujiBacklight)
    IOWorkLoop *loop = nullptr;
    IOTimerEventSource *fade = nullptr, *request = nullptr;
    uint32_t level = kDefaultLevel, from = 0, to = kDefaultLevel;
    uint64_t start = 0, period = 0;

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
    void publish(uint32_t value) {
        OSDictionary *brightness = OSDictionary::withCapacity(3), *milliNits = OSDictionary::withCapacity(3), *parameters = OSDictionary::withCapacity(2);
        OSNumber *min = OSNumber::withNumber(0ULL, 32), *max = OSNumber::withNumber(kMaxLevel, 32), *current = OSNumber::withNumber(value, 32);
        OSNumber *minMilli = OSNumber::withNumber(kMinNits * 1000ULL, 32), *maxMilli = OSNumber::withNumber(kMaxNits * 1000ULL, 32);
        OSNumber *currentMilli = OSNumber::withNumber((uint64_t)value * kMaxNits * 1000 / kMaxLevel, 32);
        if (brightness && milliNits && parameters && min && max && current && minMilli && maxMilli && currentMilli) {
            brightness->setObject("min", min); brightness->setObject("max", max); brightness->setObject("value", current);
            milliNits->setObject("min", minMilli); milliNits->setObject("max", maxMilli); milliNits->setObject("value", currentMilli);
            parameters->setObject("brightness", brightness);
            parameters->setObject("BrightnessMilliNits", milliNits);
            setProperty("IODisplayParameters", parameters);
        }
        OSSafeReleaseNULL(min); OSSafeReleaseNULL(max); OSSafeReleaseNULL(current); OSSafeReleaseNULL(minMilli); OSSafeReleaseNULL(maxMilli);
        OSSafeReleaseNULL(currentMilli); OSSafeReleaseNULL(brightness); OSSafeReleaseNULL(milliNits); OSSafeReleaseNULL(parameters);
    }
    // As ShengBacklight::publishCalibration.
    void publishCalibration() {
        const int32_t table[] = {(int32_t)(kMinNits << 16), (int32_t)(kMidNits << 16), (int32_t)(kMaxNits << 16)};
        if (OSData *marketing = OSData::withBytes(table, sizeof table)) {
            setProperty("backlight-marketing-table", marketing);
            marketing->release();
        }
        if (OSData *value = OSData::withBytes(&table[2], sizeof table[2])) {
            setProperty("LmaxProduct", value);
            value->release();
        }
        const struct {const char *key; uint32_t nits;} products[] = {{"LminProduct", kMinNits}, {"LmidProduct", kMidNits}};
        for (const auto &product : products) {
            if (OSNumber *value = OSNumber::withNumber(product.nits, 32)) {
                setProperty(product.key, value);
                value->release();
            }
        }
        OSDictionary *calibration = OSDictionary::withCapacity(6);
        if (!calibration) return;
        const struct {const char *key; uint32_t nits;} fields[] = {{"lMinProduct", kMinNits}, {"lMidProduct", kMidNits}, {"lMaxProduct", kMaxNits},
                                                                   {"lMinPanel", kMinNits}, {"lMidPanel", kMidNits}, {"lMaxPanel", kMaxNits}};
        for (const auto &field : fields) {
            if (OSNumber *number = OSNumber::withNumber((uint64_t)field.nits << 16, 32)) {
                calibration->setObject(field.key, number);
                number->release();
            }
        }
        setProperty("backlight-calibration-parameters", calibration);
        calibration->release();
    }
    // As ShengBacklight::impersonate: getMetaClass answers AppleARMBacklight's metaclass, so CoreBrightness's conformance check and
    // backboardd's sandbox profile take this service for it.
    static inline const OSMetaClass *gAppleClass = nullptr;
    static inline bool gImpersonating = false;
    static const OSMetaClass *appleMetaClass(const OSMetaClassBase *) {return gAppleClass;}
    bool impersonate() {
        enum {kSlots = 320, kGetMetaClass = 7};
        const OSSymbol *name = OSSymbol::withCString("AppleARMBacklight");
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
        PE_parse_boot_argn("backlight-control", &control, sizeof control);
        if (control == 1 && impersonate()) {
            setProperty("NativeSandboxGrantProcess", "backboardd,WindowServer,corebrightnessd");
            setProperty("backlight-control", true);
            const uint8_t force = 1;
            if (OSData *data = OSData::withBytes(&force, sizeof force)) {
                setProperty("force-brightness-control", data);
                data->release();
            }
        }
        const bool impersonated = control == 1 && gAppleClass;
        publishCalibration();
        publish(level);
        registerService();
        wuji_backlight_stats[0] = impersonated ? 4 : 3;
        WUJI_LOG("wuji backlight: published%s, dsi0 %x %s, level %x/%x\n", impersonated ? " as AppleARMBacklight" : "",
              (uint32_t)wuji_backlight_stats[3], gCmdMode ? "cmd" : "no cmd mode", level, kMaxLevel);
    }
    static IOReturn begin(OSObject *owner, void *, void *, void *, void *) {
        WujiBacklight *self = static_cast<WujiBacklight *>(owner);
        if (!self) return kIOReturnBadArgument;
        self->publishFirst();
        return kIOReturnSuccess;
    }
    // Which processes look at the service (CoreBrightness in backboardd should read backlight-control and IODisplayParameters, then set
    // brightness-nits): the first reads by key and process, in the kernel log, since no user-space log reaches the console.
    static void noteRead(const char *what, const char *key) {
        static uint32_t reads;
        if (__atomic_add_fetch(&reads, 1, __ATOMIC_RELAXED) > 48u) return;
        char who[24];
        proc_selfname(who, sizeof(who));
        WUJI_LOG("wuji backlight: %s %s by %s\n", what, key ? key : "-", who);
    }
public:
    using IOService::copyProperty;
    OSObject *copyProperty(const char *key) const override {
        noteRead("read", key);
        return IOService::copyProperty(key);
    }
    OSDictionary *dictionaryWithProperties(void) const override {
        noteRead("read all", nullptr);
        return IOService::dictionaryWithProperties();
    }
    bool startBacklight() {
        loop = IOWorkLoop::workLoop();
        fade = IOTimerEventSource::timerEventSource(this, &WujiBacklight::fadeStep);
        request = IOTimerEventSource::timerEventSource(this, &WujiBacklight::requestFired);
        if (!loop || !fade || !request) return false;
        if (loop->addEventSource(fade) || loop->addEventSource(request)) return false;
        wuji_backlight_stats[0] = 2;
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
        if (OSNumber *nits = OSDynamicCast(OSNumber, dictionary->getObject("brightness-nits"))) {
            goal = levelForNits((int32_t)nits->unsigned32BitValue());
        } else if (OSNumber *brightness = OSDynamicCast(OSNumber, dictionary->getObject("brightness"))) {
            OSNumber *fadePeriod = OSDynamicCast(OSNumber, dictionary->getObject("FadePeriod"));
            const int32_t requested = (int32_t)brightness->unsigned32BitValue();
            goal = requested < 0 ? 0 : (uint32_t)requested > kMaxLevel ? kMaxLevel : (uint32_t)requested;
            milliseconds = fadePeriod ? ((uint64_t)fadePeriod->unsigned32BitValue() * 1000) >> 16 : 0;
            if (milliseconds > 5000) milliseconds = 5000;
        } else {
            return kIOReturnSuccess;
        }
        wuji_backlight_stats[1] = wuji_backlight_stats[1] + 1;
        wuji_backlight_stats[6] = (int32_t)milliseconds;
        if (wuji_backlight_stats[1] <= 8 || (wuji_backlight_stats[1] % 100) == 0)
            WUJI_LOG("wuji backlight: request %d: level 0x%x over %llu ms\n", wuji_backlight_stats[1], goal, (unsigned long long)milliseconds);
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
OSMetaClassConstructorInit(WujiBacklight, IOService, )
OSDefineDefaultStructors(WujiBacklight, IOService)
#else
OSDefineMetaClassAndStructors(WujiBacklight, IOService)
#endif

// LegacyDisplayProbe.cpp's late probe: map DSI0, check it is in command mode (CTRL: DSI_EN and CMD_MODE_EN, as pudding), publish.
extern "C" void wuji_backlight_start(void) {
    uint32_t on = 1;
    PE_parse_boot_argn("wuji-backlight", &on, sizeof on);
    if (!on || wuji_backlight_stats[0]) return;
    IODeviceMemory *memory = IODeviceMemory::withRange(kDsi0, 0x1000);
    gMap = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    gDsi = gMap ? reinterpret_cast<volatile uint32_t *>(gMap->getVirtualAddress()) : nullptr;
    if (!gDsi) {wuji_backlight_stats[0] = -1; WUJI_LOG("wuji backlight: DSI0 not mapped\n"); return;}
    const uint32_t ctrl = rd(0x04u);
    wuji_backlight_stats[3] = (int32_t)ctrl;
    gCmdMode = (ctrl & 5u) == 5u;
    wuji_backlight_stats[0] = 1;
    WujiBacklight *backlight = OSTypeAlloc(WujiBacklight);
    if (!backlight || !backlight->init() || !backlight->attach(IOService::getPlatform()) || !backlight->startBacklight()) {
        if (backlight) backlight->release();
        wuji_backlight_stats[0] = -3;
        WUJI_LOG("wuji backlight: service not started\n");
        return;
    }
    backlight->release();
}

// WujiPower.cpp's panel commands go out through the same FIFO sequence (WujiPower.h; defined last, so the file's statics keep
// their order in __bss and no padding is added). -1: DSI0 not mapped or not in command mode (the
// backlight did not start), 1: CMD_DMA_DONE, 0: timed out. The caller holds WujiPower's FIFO lock; count must be even (at most 2).
extern "C" int wuji_backlight_fifo_send(const uint32_t *words, unsigned count, uint32_t bytes, bool lowPower) {
    if (!gDsi || !gCmdMode || !words || !count || count > 2 || (count & 1u)) return -1;
    int waited = 0;
    return fifoKick(words, count, bytes, lowPower, &waited) ? 1 : 0;
}
