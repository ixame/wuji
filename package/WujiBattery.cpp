// SPDX-License-Identifier: BSD-2-Clause-Patent
// The battery of wuji (Lenovo Y700 TB324ZC, SM8850) as iOS reads it: boot argument wuji-battery=2 (default 0, off; 1 only surveys the
// SOCCP link, WujiSoccp.cpp). An IOPMPowerSource whose values come from Qualcomm's battery manager on the SOCCP over the PMIC GLINK
// channel "PMIC_RTR_SOCCP_APPS" (Android's DT pmic-glink, qcom,subsys-name "soccp", battery-charger "qcom,battery-charger"). wuji has no
// fuel gauge on the I2C buses the main processor drives (Android's DT: only smart amplifiers, redriver, eUSB2 repeater, LED, haptics,
// NFC and camera parts there); the gauge is the PMIC's (pmih010x QBG) and the chargers (two SMB1501, the CPS4061 wireless receiver) sit
// on the SOCCP's own I2C bus (pmic-glink-debug i2c@104), so everything comes from the battery manager.
//
// This is UniXNU-sheng's package/ShengBattery.cpp (its class, work loop, ring, timers, refresh cycle and properties) with its
// Xiaomi-only parts left out: the charger authentication (ShengChargeAuth.c: Xiaomi's PMIC GLINK protocol and keys), the keyboard cover
// write, the USB-C owner (UCSI, QcomDwc3) on the same channel. The message codec is sheng's ShengBattmgr.c with qti_ids (the firmware is
// Qualcomm's numbering, not Xiaomi's; boot argument wuji-battery-qti=0 asks with sheng's ids instead, for the device test). As pandora
// (data-a-live pandora_adsp.c "Only reads go out; charging stays the SOCCP's"), nothing is written by default: sheng's input current
// limit on a computer's port is off unless boot argument usb-sdp-ma=N asks for it.
//
// powerd finds every IOPMPowerSource, reads CurrentCapacity/MaxCapacity, IsCharging, ExternalConnected, voltage, amperage and
// AdapterDetails and listens for the status change message updateStatus sends; the status bar, the lock screen's charging state and
// Settings > Battery follow from that.
//
// Design (sheng's): everything runs on the service's work loop. The SOCCP thread's callbacks only copy a message into a small ring and
// signal an IOInterruptEventSource (no provider: a software event), so that thread never waits for this driver. One request is in flight
// at a time; a 2 s timer gives up on an unanswered one. Battery notifications start a refresh at once, and a 30 s timer refreshes in any
// case (the fields that hardly change, every 20th time, still every 10 min). wuji B1: from the fourth cycle on, a power row ("wuji power:")
// at most every 25 s (powerRow).
//
// wuji b11: the low-battery guard (guardCheck, no wuji-f bit). iPadOS itself only warns (powerd, SpringBoard's low-power alerts); a real
// device relies on its gauge cutting off, and an orderly shutdown is not available here: launchd's halt is held by 0016 and reset by
// 0035, and reboot_kernel's unmount pass is the known vnode_rele_ext panic (wuji 6d639da, aston boot 5, sheng porting.toml). So the
// guard ends the boot the way every wuji boot ends: at "critical" (no external power, discharging, uptime >= 120 s, and <= 3 % with the
// cell below 3800 mV on two refreshes in a row or <= 3450 mV on three), a 60 s grace that external power cancels, then sync (kernel sync(), on its own thread,
// waited for at most 10 s) and 0035's autoreset flag (wuji_autoreset_note_reboot: the autoreset thread flushes the log and does the PSCI
// SYSTEM_RESET2 warm reset 5 s later). Android then shuts down at its own empty point. AtCriticalLevel stays sheng's <= 2 % (publish).
// While the battery is low on battery power the refresh runs every 10 s instead of 30 s. Plugged in, the guard only logs its row.
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include "WujiLog.h"
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <IOKit/pwr_mgt/IOPMPowerSource.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSSymbol.h>
#include <pexpert/pexpert.h>
extern "C" {
#include "ShengAdsp.h"
#include "ShengBattmgr.h"
}

extern "C" void wuji_soccp_probe(unsigned mode);  // WujiSoccp.cpp
// sheng's statistics words, unchanged: [0] stage (1 class up, 2 channel registered, 3 channel up, 4 published; negative: the step that
// failed), [1] percent, [2] mV, [3] mA, [4] temperature (raw), [5] flags (bit 0 present, 1 external, 2 charging, 3 full, 4 notifications
// enabled), [6] refresh cycles, [7] answers, [8] timeouts | errors << 16, [9] notifications, [10] USB type (raw), [11] full mAh, [12]
// design mAh, [13] cycles, [14] messages dropped (ring full) | ignored << 16, [15] send refusals
extern "C" {volatile int32_t native_battery_stats[16];}
// The raw readings behind the values: [0] capacity property (hundredths of a percent), [1] gauge 1 remaining, [2] gauge 1 full, [3] gauge 2
// remaining, [4] gauge 2 full, [5] temperature property, [6] current property (uA, discharge positive), [7] valid field bits, [8] the field
// the last timeout skipped (-1 none)
extern "C" {volatile int32_t native_battery_raw[10];}
// The charger as the firmware reports it (-1 no reading): [0] USB online, [1] USB type, [2] adapter type, [3] the board's adapter type,
// [4] input current limit mA, [5] the most the port offers mA, [6] USB mV, [7] USB mA, [8] battery status, [9] charge type, [10] thermal
// level, [11] charge current mA, [12] adapter watts, [13] bits: 0 cell 1 authenticated, 1 cell 2, 2 PD adapter authenticated, 3 input
// suspended (each with bit +8 set when read), [14] limit sets | tries << 8 | port type << 16, [15] last limit result
extern "C" {volatile int32_t native_charger_stats[16];}

namespace {
constexpr uint32_t kRequestMs = 2000, kRefreshMs = 30000, kSlowEvery = 20, kRing = 16, kMessage = 560;
// wuji: the message ring lives outside the class (one service), allocated at start: inside the class, its kalloc_type signature took
// 1.2 KB of the kernel's __TEXT, and as a static array its 9 KB did not fit the kernel's __DATA (apfs-90 builds).
struct RingSlot {uint32_t length; uint8_t data[kMessage];};
RingSlot *gRing;
// wuji: the first refresh cycles are logged in full, so a device test shows whether the property ids are the firmware's (qti_ids).
constexpr uint32_t kLoggedCycles = 3;
// wuji B1: the last power row (mach time) and the charge counter then; outside the class as gRing (its kalloc_type signature is __TEXT).
uint64_t gRowAt;
int32_t gRowUah;
// wuji b11 low-battery guard (guardCheck); outside the class for the same reason as gRing.
constexpr uint32_t kLowRefreshMs = 10000, kGuardPercent = 3, kGuardMv = 3450, kGuardPercentHits = 2, kGuardMvHits = 3;
// A gauge reading of <= 3 % counts only while the cell voltage agrees (below this, or unread): a cell that is really at 3 % and
// discharging sits near 3.5 V (Android healthd here: 4456 mV at 100 %), so this never holds back a real trigger, only a gauge glitch.
constexpr int kGuardPercentAgreeMv = 3800;
constexpr uint32_t kGuardGraceS = 60, kGuardSyncMs = 10000, kGuardMinUptimeS = 120, kGuardRowS = 300;
constexpr uint64_t kGuardSameRefreshNs = 8000000000ull;   // cycles closer than this (a notification burst) count as one refresh
enum GuardState : uint32_t {GuardIdle = 0, GuardGrace = 1, GuardSyncing = 2, GuardDone = 3};
volatile uint32_t gGuardState, gGuardCancel, gGuardSyncDone;
bool gGuardFast, gGuardDryShown;
uint32_t gGuardPercentHits, gGuardMvHits;
uint64_t gGuardLastNs, gGuardRowNs;
}
extern "C" void wuji_autoreset_note_reboot(void) __attribute__((weak_import));   // 0035 (bsd/kern/kern_xxx.c): reset 5 s later
extern "C" void wuji_poweroff_request(void) __attribute__((weak_import));        // 0087: sync, then PSCI SYSTEM_OFF (reset fallback)
extern "C" int sync(void *p, void *uap, int32_t *retval);                         // bsd/vfs/vfs_syscalls.c: every mount, MNT_NOWAIT

namespace {
// The guard's words, in __DATA_CONST as WUJI_LOG's formats (the kernel's __TEXT has to fit a hole of the original __PRELINK_TEXT).
#define GUARD_TEXT(name, text) const char name[] __attribute__((section("__DATA_CONST,__const"))) = text
GUARD_TEXT(kGuardIdle, "idle");
GUARD_TEXT(kGuardGrace, "grace");
GUARD_TEXT(kGuardSyncing, "syncing");
GUARD_TEXT(kGuardDone, "done");
GUARD_TEXT(kGuardFastText, " fast");
GUARD_TEXT(kGuardNone, "");
GUARD_TEXT(kGuardSyncLate, "still running, going on");
#undef GUARD_TEXT
uint64_t uptimeNs() {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns;
}
void guardSyncThread(void *, wait_result_t) {
    (void)sync(nullptr, nullptr, nullptr);
    __atomic_store_n(&gGuardSyncDone, 1u, __ATOMIC_RELEASE);
    thread_terminate(current_thread());
}
// The grace, then the bounded sync and the reset request. Runs on its own thread so the work loop never waits.
void guardThread(void *, wait_result_t) {
    for (uint32_t i = 0; i < kGuardGraceS; ++i) {
        IOSleep(1000);
        if (__atomic_load_n(&gGuardCancel, __ATOMIC_ACQUIRE)) {
            __atomic_store_n(&gGuardState, (uint32_t)GuardIdle, __ATOMIC_RELEASE);
            WUJI_LOG("wuji battery guard: external power returned, reset cancelled after %u s\n", i + 1);
            thread_terminate(current_thread());
            return;
        }
    }
    __atomic_store_n(&gGuardState, (uint32_t)GuardSyncing, __ATOMIC_RELEASE);
    WUJI_LOG("wuji battery guard: grace over; sync (at most %u ms)\n", kGuardSyncMs);
    const uint64_t from = uptimeNs();
    thread_t syncer = nullptr;
    if (kernel_thread_start(guardSyncThread, nullptr, &syncer) == KERN_SUCCESS) thread_deallocate(syncer);
    else __atomic_store_n(&gGuardSyncDone, 1u, __ATOMIC_RELEASE);
    for (uint32_t waited = 0; waited < kGuardSyncMs && !__atomic_load_n(&gGuardSyncDone, __ATOMIC_ACQUIRE); waited += 100) IOSleep(100);
    const bool done = __atomic_load_n(&gGuardSyncDone, __ATOMIC_ACQUIRE) != 0;
    WUJI_LOG("wuji battery guard: sync %s after %llu ms\n", done ? kGuardDone : kGuardSyncLate, (uptimeNs() - from) / 1000000ull);
    __atomic_store_n(&gGuardState, (uint32_t)GuardDone, __ATOMIC_RELEASE);
    if (&wuji_poweroff_request) {
        WUJI_LOG("wuji battery guard: low battery: powering off (0087: volume sync, then PSCI SYSTEM_OFF)\n");
        wuji_poweroff_request();
    } else if (&wuji_autoreset_note_reboot) {
        WUJI_LOG("wuji battery guard: low battery: resetting through wuji-autoreset (log flush, PSCI reset in 5 s)\n");
        wuji_autoreset_note_reboot();
    } else {
        WUJI_LOG("wuji battery guard: low battery, but this kernel has no reset service: no reset\n");
    }
    thread_terminate(current_thread());
}
}

class WujiBattery : public IOPMPowerSource {
    OSDeclareDefaultStructors(WujiBattery)
    IOWorkLoop *loop = nullptr;
    IOTimerEventSource *request = nullptr, *refresh = nullptr;
    IOInterruptEventSource *inbox = nullptr;
    IOSimpleLock *ringLock = nullptr;
    uint32_t ringHead = 0, ringCount = 0;
    volatile uint32_t channelUp = 0, channelChanged = 0, channelLost = 0;
    bool wasUp = false, published = false;
    uint32_t refreshes = 0;
    ShengBattmgr bm;
    uint32_t sdpLimit = 0;
    uint8_t qtiIds = 1;  // wuji: ShengBattmgr.h qti_ids, kept across the codec's re-inits as sheng keeps sdpLimit
    ShengAdspChannel *channel = nullptr;

    // sheng's reset of the codec after a lost channel, with the settings it must keep.
    void resetCodec() {
        sheng_battmgr_init(&bm);
        bm.sdp_limit_ua = sdpLimit;
        bm.qti_ids = qtiIds;
    }

    static void dspState(void *context, int up) {
        WujiBattery *self = static_cast<WujiBattery *>(context);
        if (!up) __atomic_store_n(&self->channelLost, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&self->channelUp, up ? 1u : 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&self->channelChanged, 1u, __ATOMIC_RELEASE);
        self->inbox->interruptOccurred(nullptr, nullptr, 0);
    }
    static void dspReceive(void *context, const uint8_t *data, uint32_t length) {
        WujiBattery *self = static_cast<WujiBattery *>(context);
        IOSimpleLockLock(self->ringLock);
        if (self->ringCount < kRing && length <= kMessage) {
            auto &slot = gRing[(self->ringHead + self->ringCount) % kRing];
            memcpy(slot.data, data, length);
            slot.length = length;
            self->ringCount++;
        } else {
            native_battery_stats[14] = native_battery_stats[14] + 1;
        }
        IOSimpleLockUnlock(self->ringLock);
        self->inbox->interruptOccurred(nullptr, nullptr, 0);
    }

    // sheng's pump without the charger authentication queue that shared it.
    void pump() {
        if (!wasUp) return;
        if (bm.in_flight || bm.limit_in_flight || bm.keyboard_in_flight >= 0) return;
        // wuji: without usb-sdp-ma no limit goes out at all; the codec still asks for 1.5 A on a charging downstream port (CDP).
        if (!sdpLimit) bm.limit_due = 0;
        uint8_t out[SHENG_BATTMGR_REQUEST_BYTES];
        const uint32_t n = sheng_battmgr_next(&bm, out);
        if (!n) return;
        if (sheng_adsp_send(channel, out, n)) native_battery_stats[15] = native_battery_stats[15] + 1;  // the timer skips the field
        request->setTimeoutMS(kRequestMs);
    }
    void number(const char *key, int64_t value) {
        const OSSymbol *symbol = OSSymbol::withCString(key);
        OSNumber *n = OSNumber::withNumber((unsigned long long)value, 32);
        if (symbol && n) setPSProperty(symbol, n);
        OSSafeReleaseNULL(n); OSSafeReleaseNULL(symbol);
    }
    void flag(const char *key, bool value) {
        const OSSymbol *symbol = OSSymbol::withCString(key);
        if (symbol) setPSProperty(symbol, value ? kOSBooleanTrue : kOSBooleanFalse);
        OSSafeReleaseNULL(symbol);
    }
    void recordRaw() {
        static const int fields[8] = {BmCapacity, BmGauge1Remaining, BmGauge1Full, BmGauge2Remaining, BmGauge2Full, BmTemperature, BmCurrent, -1};
        for (unsigned i = 0; i < 7; ++i) native_battery_raw[i] = (bm.valid >> fields[i]) & 1 ? bm.value[fields[i]] : -999999;
        native_battery_raw[7] = (int32_t)bm.valid;
        native_battery_raw[8] = bm.last_timeout;
        static const int charger[13] = {BmUsbOnline, BmUsbType, BmUsbAdapter, BmRealType, BmUsbLimit, BmUsbMax, BmUsbVoltage, BmUsbCurrent,
                                        BmStatus, BmChargeType, BmThermalLevel, BmChargeCurrent, BmPowerMax};
        static const int milli[13] = {0, 0, 0, 0, 1, 1, 1, 1, 0, 0, 0, 1, 0};
        for (unsigned i = 0; i < 13; ++i)
            native_charger_stats[i] = (bm.valid >> charger[i]) & 1 ? (milli[i] ? bm.value[charger[i]] / 1000 : bm.value[charger[i]]) : -1;
        static const int bits[4] = {BmAuthentic, BmSlaveAuthentic, BmPdVerified, BmInputSuspend};
        int32_t flags = 0;
        for (unsigned i = 0; i < 4; ++i)
            if ((bm.valid >> bits[i]) & 1) flags |= (bm.value[bits[i]] != 0) << i | 1 << (i + 8);
        native_charger_stats[13] = flags;
        native_charger_stats[14] = (int32_t)(bm.limit_sets | bm.limit_tries << 8 | (uint32_t)(bm.limit_port & 0xff) << 16);
        native_charger_stats[15] = bm.limit_result;
    }
    // wuji: the device test's evidence for the property ids. Android's healthd on this tablet (apfs-82 dmesg): "l=100 v=4456 t=37.7
    // ... fc=7233000 cc=17 chg=a", so with the right ids capacity reads about 10000, voltage about 4456000, temperature about 3770,
    // full about 7233000 and cycles about 17.
    void logCycle() {
        if (bm.cycles_done > kLoggedCycles) return;
        static const struct {int field; const char *name;} shown[] = {
            {BmStatus, "status"}, {BmPresent, "present"}, {BmCapacity, "capacity"}, {BmVoltage, "uV"}, {BmCurrent, "uA"},
            {BmTemperature, "temp"}, {BmCharge, "uAh"}, {BmFull, "full"}, {BmDesign, "design"}, {BmCycles, "cycles"},
            {BmTimeToFull, "ttf"}, {BmTimeToEmpty, "tte"}, {BmUsbOnline, "usb"}, {BmUsbType, "usbtype"}, {BmUsbVoltage, "usbuV"},
            {BmUsbCurrent, "usbuA"}, {BmUsbLimit, "icl"}};
        char line[400];
        int at = snprintf(line, sizeof line, "wuji battery: cycle %u (ids %s):", bm.cycles_done, bm.qti_ids ? "qti" : "sheng");
        for (const auto &s : shown) {
            if (at >= (int)sizeof line - 24) break;
            if ((bm.valid >> s.field) & 1) at += snprintf(line + at, sizeof line - at, " %s=%d", s.name, bm.value[s.field]);
            else at += snprintf(line + at, sizeof line - at, " %s=?", s.name);
        }
        WUJI_LOG("%s (answers %u errors %u timeouts %u ignored %u)\n", line, bm.responses, bm.errors, bm.timeouts, bm.ignored);
    }
    // wuji B1 (P2): after the full cycles above, one power row per refresh (30 s; notification refreshes in between are skipped): the
    // battery (uV, uA with discharge positive, the charge counter uAh, temperature, status) and the USB input (uV, uA, input current
    // limit), with in = USB uV x uA, bat = battery uV x uA (positive: the cell supplies the system) and sys = in + bat, all in mW. At
    // 100 % on USB the cell still moves (live127 -90 mA, apfs-100 +228 mA), so in alone is not the system's power. dQ is the charge
    // counter's change since the last row, and its mW the average the cell gave (+) or took (-) over that span. -1: no reading.
    void powerRow() {
        if (bm.cycles_done <= kLoggedCycles) return;
        const uint64_t now = mach_absolute_time();
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(now - gRowAt, &ns);
        if (gRowAt && ns < 25000000000ull) return;
        auto get = [this](int field) -> int64_t { return (bm.valid >> field) & 1 ? (int64_t)bm.value[field] : -1; };
        const int64_t uv = get(BmVoltage), ua = (bm.valid >> BmCurrent) & 1 ? (int64_t)bm.value[BmCurrent] : 0, uah = get(BmCharge);
        const int64_t usbUv = get(BmUsbVoltage), usbUa = get(BmUsbCurrent);
        const int64_t in = usbUv > 0 && usbUa > 0 ? usbUv * usbUa / 1000000000 : 0, bat = uv > 0 ? uv * ua / 1000000000 : 0;
        int64_t dq = 0, dqMw = 0;
        const uint64_t secs = ns / 1000000000ull;
        if (gRowAt && gRowUah > 0 && (bm.valid >> BmCharge) & 1 && secs) {
            dq = uah - gRowUah;
            dqMw = uv > 0 ? -dq * 3600 * uv / (int64_t)secs / 1000000000 : 0;
        }
        WUJI_LOG("wuji power: bat %lld uV %lld uA %lld uAh temp %lld st %lld | usb %lld uV %lld uA icl %lld | in %lld mW bat %lld mW "
                 "sys %lld mW | dQ %lld uAh in %llu s (%lld mW)\n", uv, (bm.valid >> BmCurrent) & 1 ? ua : -1, uah, get(BmTemperature),
                 get(BmStatus), usbUv, usbUa, get(BmUsbLimit), in, bat, in + bat, dq, gRowAt ? secs : 0ull, dqMw);
        gRowAt = now;
        if ((bm.valid >> BmCharge) & 1) gRowUah = (int32_t)uah;
    }
    // wuji b11: the low-battery guard (file comment). Every finished refresh cycle; cycles within 8 s of the last one that counted are
    // one refresh (a notification burst), except that external power cancels a running grace at once.
    void guardCheck(const ShengBatterySnapshot &s) {
        const uint64_t now = uptimeNs();
        const bool external = !s.external_known || s.external;   // unknown counts as plugged: never trigger on a missing reading
        const bool discharging = !external && s.current_ma < 0;  // snapshot current: positive while the cell takes charge
        gGuardFast = !external && ((s.charge_known && s.percent <= 10) || (s.voltage_mv > 0 && s.voltage_mv < 3600));
        const uint32_t state = __atomic_load_n(&gGuardState, __ATOMIC_ACQUIRE);
        if (state == GuardGrace && external) __atomic_store_n(&gGuardCancel, 1u, __ATOMIC_RELEASE);
        if (!gGuardRowNs || now - gGuardRowNs >= kGuardRowS * 1000000000ull) {
            if (!gGuardRowNs)
                WUJI_LOG("wuji battery guard: on (critical = no external power, discharging, uptime >= %u s, <= %u %% below %d mV on %u "
                         "refreshes or <= %u mV on %u; grace %u s, then sync <= %u ms and wuji-autoreset; AtCriticalLevel stays <= 2 %%)\n",
                         kGuardMinUptimeS, kGuardPercent, kGuardPercentAgreeMv, kGuardPercentHits, kGuardMv, kGuardMvHits, kGuardGraceS,
                         kGuardSyncMs);
            gGuardRowNs = now;
            WUJI_LOG("wuji battery guard: %d%% %d mV %d mA ext %d%s -> %s (hits %u/%u)\n", s.percent, s.voltage_mv, s.current_ma,
                     s.external_known ? s.external : -1, gGuardFast ? kGuardFastText : kGuardNone,
                     state == GuardIdle ? kGuardIdle : state == GuardGrace ? kGuardGrace : state == GuardSyncing ? kGuardSyncing : kGuardDone,
                     gGuardPercentHits, gGuardMvHits);
        }
        if (state != GuardIdle) return;
        if (gGuardLastNs && now - gGuardLastNs < kGuardSameRefreshNs) return;
        gGuardLastNs = now;
        const bool low = discharging && s.charge_known && s.percent <= (int)kGuardPercent &&
                         (s.voltage_mv <= 0 || s.voltage_mv < kGuardPercentAgreeMv);
        const bool weak = discharging && s.voltage_mv > 0 && s.voltage_mv <= (int)kGuardMv;
        gGuardPercentHits = low ? gGuardPercentHits + 1 : 0;
        gGuardMvHits = weak ? gGuardMvHits + 1 : 0;
        if (gGuardPercentHits < kGuardPercentHits && gGuardMvHits < kGuardMvHits) return;
        if (now < kGuardMinUptimeS * 1000000000ull) {
            if (!gGuardDryShown)
                WUJI_LOG("wuji battery guard: critical (%d%%, %d mV, %d mA) at %llu s: would reset (dry, uptime < %u s)\n", s.percent,
                         s.voltage_mv, s.current_ma, now / 1000000000ull, kGuardMinUptimeS);
            gGuardDryShown = true;
            return;
        }
        __atomic_store_n(&gGuardCancel, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&gGuardSyncDone, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&gGuardState, (uint32_t)GuardGrace, __ATOMIC_RELEASE);
        gGuardPercentHits = gGuardMvHits = 0;
        WUJI_LOG("wuji battery guard: critical (%d%%, %d mV, %d mA out) at %llu s: reset in %u s unless external power returns\n",
                 s.percent, s.voltage_mv, -s.current_ma, now / 1000000000ull, kGuardGraceS);
        thread_t thread = nullptr;
        if (kernel_thread_start(guardThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
        else __atomic_store_n(&gGuardState, (uint32_t)GuardIdle, __ATOMIC_RELEASE);
    }
    void publish() {
        ShengBatterySnapshot s;
        sheng_battmgr_snapshot(&bm, &s);
        setBatteryInstalled(s.present);
        if (s.external_known) {
            setExternalConnected(s.external);
            setExternalChargeCapable(s.external);
            // macOS powerd reads AppleRawExternalConnected to decide whether displayed capacity may rise while charging.
            flag("AppleRawExternalConnected", s.external);
        }
        if (s.external_known && s.status_known) setIsCharging(s.charging);
        setAtCriticalLevel(s.critical);
        setCurrentCapacity((unsigned)s.percent);
        setMaxCapacity(100);
        setVoltage((unsigned)(s.voltage_mv > 0 ? s.voltage_mv : 0));
        setAmperage(s.current_ma);
        if (s.cycles > 0) setCycleCount((unsigned)s.cycles);
        setTimeRemaining(s.charging ? (s.time_to_full_min >= 0 ? s.time_to_full_min : 0xffff)
                                    : (s.time_to_empty_min >= 0 ? s.time_to_empty_min : 0xffff));
        if (s.external_known && s.status_known) flag("FullyCharged", s.fully_charged);
        number("InstantAmperage", s.current_ma);
        if (s.temperature_valid) number("Temperature", s.temperature);
        if (s.raw_mah > 0) number("AppleRawCurrentCapacity", s.raw_mah);
        if (s.full_mah > 0) {number("AppleRawMaxCapacity", s.full_mah); number("NominalChargeCapacity", s.full_mah);}
        if (s.design_mah > 0) number("DesignCapacity", s.design_mah);
        OSDictionary *adapter = OSDictionary::withCapacity(5);
        if (adapter) {
            OSNumber *family = OSNumber::withNumber(s.adapter_family, 32);
            if (family) {adapter->setObject(kIOPMPSAdapterDetailsFamilyKey, family); family->release();}
            if (s.external) {
                OSNumber *w = OSNumber::withNumber((unsigned long long)s.adapter_watts, 32), *mv = OSNumber::withNumber((unsigned long long)s.adapter_mv, 32),
                         *ma = OSNumber::withNumber((unsigned long long)s.adapter_ma, 32);
                if (w) {adapter->setObject(kIOPMPSAdapterDetailsWattsKey, w); w->release();}
                if (mv) {adapter->setObject(kIOPMPSAdapterDetailsVoltage, mv); mv->release();}
                if (ma) {adapter->setObject(kIOPMPSAdapterDetailsAmperageKey, ma); ma->release();}
            }
            const OSSymbol *key = OSSymbol::withCString(kIOPMPSAdapterDetailsKey);
            if (key) setPSProperty(key, adapter);
            OSSafeReleaseNULL(key);
            adapter->release();
        }
        native_battery_stats[1] = s.percent; native_battery_stats[2] = s.voltage_mv; native_battery_stats[3] = s.current_ma;
        native_battery_stats[4] = s.temperature;
        native_battery_stats[5] = s.present | s.external << 1 | s.charging << 2 | s.fully_charged << 3 | bm.enabled << 4;
        native_battery_stats[10] = (bm.valid >> BmUsbType) & 1 ? bm.value[BmUsbType] : -1;
        native_battery_stats[11] = s.full_mah; native_battery_stats[12] = s.design_mah; native_battery_stats[13] = s.cycles;
        recordRaw();
        logCycle();
        powerRow();
        guardCheck(s);
        if (!published && !s.charge_known) {
            WUJI_LOG("wuji battery: not published yet (no charge reading, cycle %u)\n", bm.cycles_done);
            return;  // no charge reading yet: 0 % would read as an empty battery
        }
        if (!published) {
            // The properties are in place before anyone finds the service.
            published = true;
            WUJI_LOG("wuji battery: registering (%d%%)\n", s.percent);
            registerService();
            native_battery_stats[0] = 4;
            WUJI_LOG("wuji battery: published: %d%%, %d mV, %d mA, %s\n", s.percent, s.voltage_mv, s.current_ma,
                  s.external ? (s.charging ? "charging" : "plugged in") : "on battery");
        }
        updateStatus();
    }
    void counters() {
        native_battery_stats[6] = (int32_t)bm.cycles_done;
        native_battery_stats[7] = (int32_t)bm.responses;
        native_battery_stats[8] = (int32_t)(bm.timeouts | bm.errors << 16);
        native_battery_stats[9] = (int32_t)bm.notifications;
        native_battery_stats[14] = (native_battery_stats[14] & 0xffff) | (int32_t)(bm.ignored << 16);
    }
    void handle(int result) {
        if (result == BmCycleDone) publish();
        pump();
        counters();
    }

    static void inboxAction(OSObject *owner, IOInterruptEventSource *, int) {
        WujiBattery *self = OSDynamicCast(WujiBattery, owner);
        if (!self || !__atomic_load_n(&self->channel, __ATOMIC_ACQUIRE)) return;
        if (__atomic_exchange_n(&self->channelChanged, 0u, __ATOMIC_ACQ_REL)) {
            const bool up = __atomic_load_n(&self->channelUp, __ATOMIC_ACQUIRE) != 0;
            // A down/up pair may coalesce into one event. Remember the loss so the codec starts over.
            if (__atomic_exchange_n(&self->channelLost, 0u, __ATOMIC_ACQ_REL)) {
                self->request->cancelTimeout();
                self->resetCodec();
                self->wasUp = false;
            }
            const bool before = self->wasUp;
            self->wasUp = up;
            if (up && !before) {
                native_battery_stats[0] = self->published ? 4 : 3;
                uint8_t enable[SHENG_BATTMGR_ENABLE_BYTES];
                sheng_adsp_send(self->channel, enable, sheng_battmgr_enable_request(enable));
                sheng_battmgr_refresh(&self->bm, 1);
                self->pump();
                self->refresh->setTimeoutMS(kRefreshMs);
            }
            if (!up && before) {
                self->request->cancelTimeout();
                self->resetCodec();
            }
        }
        for (;;) {
            uint8_t data[kMessage];
            uint32_t length = 0;
            IOSimpleLockLock(self->ringLock);
            if (self->ringCount) {
                auto &slot = gRing[self->ringHead];
                length = slot.length;
                memcpy(data, slot.data, length);
                self->ringHead = (self->ringHead + 1) % kRing;
                self->ringCount--;
            }
            IOSimpleLockUnlock(self->ringLock);
            if (!length) break;
            // sheng hands the USB-C owner's messages (32779) to QcomDwc3's UCSI here; wuji has no USB driver yet, so the codec ignores them.
            const int result = sheng_battmgr_receive(&self->bm, data, length);
            if (result == BmAnswer || result == BmCycleDone) self->request->cancelTimeout();
            self->handle(result);
        }
    }
    static void requestAction(OSObject *owner, IOTimerEventSource *) {
        WujiBattery *self = OSDynamicCast(WujiBattery, owner);
        if (!self || !self->wasUp) return;
        const uint32_t before = self->bm.cycles_done;
        sheng_battmgr_timeout(&self->bm);
        self->handle(self->bm.cycles_done != before ? BmCycleDone : BmAnswer);
    }
    static void refreshAction(OSObject *owner, IOTimerEventSource *sender) {
        WujiBattery *self = OSDynamicCast(WujiBattery, owner);
        if (!self || !self->wasUp) return;
        sheng_battmgr_refresh(&self->bm, ++self->refreshes % kSlowEvery == 0);
        self->handle(BmAnswer);
        sender->setTimeoutMS(gGuardFast ? kLowRefreshMs : kRefreshMs);   // wuji b11: every 10 s while low on battery power
    }

public:
    bool startBattery() {
        // wuji: reads only unless asked (pandora's rule); sheng's codec defaults to 900 mA on a computer's port.
        uint32_t ma = 0;
        PE_parse_boot_argn("usb-sdp-ma", &ma, sizeof ma);
        sdpLimit = ma > 3000 ? 3000000u : ma * 1000u;
        uint32_t qti = 1;
        PE_parse_boot_argn("wuji-battery-qti", &qti, sizeof qti);
        qtiIds = qti != 0;
        resetCodec();
        loop = IOWorkLoop::workLoop();
        ringLock = IOSimpleLockAlloc();
        inbox = IOInterruptEventSource::interruptEventSource(this, &WujiBattery::inboxAction);
        request = IOTimerEventSource::timerEventSource(this, &WujiBattery::requestAction);
        refresh = IOTimerEventSource::timerEventSource(this, &WujiBattery::refreshAction);
        if (!loop || !ringLock || !inbox || !request || !refresh || loop->addEventSource(inbox) != kIOReturnSuccess ||
            loop->addEventSource(request) != kIOReturnSuccess || loop->addEventSource(refresh) != kIOReturnSuccess)
            return false;
        native_battery_stats[0] = 1;
        const ShengAdspClient client = {&WujiBattery::dspState, &WujiBattery::dspReceive};
        // wuji: the SOCCP's channel (sheng: "PMIC_RTR_ADSP_APPS" on its DSP); sheng's four 1 KiB receive intents, not the initiator.
        ShengAdspChannel *opened = sheng_adsp_channel("PMIC_RTR_SOCCP_APPS", 1024, 4, 0, &client, this);
        if (!opened) return false;
        native_battery_stats[0] = 2;   // before the store: the work loop sets 3 once it sees the channel up
        __atomic_store_n(&channel, opened, __ATOMIC_RELEASE);
        // The channel may have come up (dspState) before `channel` was set, when inboxAction returned without consuming the event:
        // look again now (channelChanged is still set in that case; otherwise the action only drains the empty ring).
        inbox->interruptOccurred(nullptr, nullptr, 0);
        return true;
    }
};
OSDefineMetaClassAndStructors(WujiBattery, IOPMPowerSource)

// LegacyDisplayProbe.cpp's late probe. wuji-battery: 0 (default) nothing, 1 the SOCCP survey only (reads), 2 the SOCCP attach and this
// service, 3 as 2 with the SOCCP loaded and started first when it is not ready (WujiSoccpStart.c).
// The class registers through the kernel's own initializers, as WujiBacklight's does.
extern "C" void wuji_battery_start(void) {
    unsigned mode = 0;
    PE_parse_boot_argn("wuji-battery", &mode, sizeof mode);
    if (!mode || native_battery_stats[0]) return;
    wuji_soccp_probe(mode);
    if (mode < 2) return;
    if (!gRing) gRing = static_cast<RingSlot *>(IOMallocZeroData(kRing * sizeof(RingSlot)));
    if (!gRing) {native_battery_stats[0] = -1; return;}
    WujiBattery *battery = OSTypeAlloc(WujiBattery);
    if (!battery || !battery->init() || !battery->attach(IOService::getPlatform())) {
        if (battery) battery->release();
        native_battery_stats[0] = -1;
        WUJI_LOG("wuji battery: service not created\n");
        return;
    }
    if (!battery->startBattery()) {
        native_battery_stats[0] = native_battery_stats[0] > 0 ? -native_battery_stats[0] - 1 : -1;
        battery->detach(IOService::getPlatform());
        battery->release();
        WUJI_LOG("wuji battery: service not started (%d)\n", native_battery_stats[0]);
        return;
    }
    battery->release();  // the platform's attachment keeps it
}
