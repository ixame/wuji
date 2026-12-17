// SPDX-License-Identifier: BSD-2-Clause-Patent
// Power and volume buttons of wuji (boot argument buttons=1), sent as the Consumer Power, Volume Increment and Volume Decrement bits
// of the HID input device's report 2 (drivers/ShengHidInput), as UniXNU-sheng's package/ButtonProbe.cpp sends them: its sink,
// statistics word layout, synthetic press and boot argument are kept. Only the hardware side differs, because the SM8850 is not
// the SM8550:
// - The SPMI arbiter is version 8 ("qcom,canoe-spmi-pmic-arb", Linux drivers/spmi/spmi-pmic-arb.c v8), as wuji's live devicetree
//   (Android: arbiter@c400000 reg core/chnls/obsrvr/chnl_map) and data-a-live's pandora keys driver for the same SoC
//   (xnu/patches/0128-pandora-keys-spmi-v8-tlmm.patch, 0130) give it: core 0x0c400000 (FEATURES +4: bus 0 APID count, 13 bits),
//   APID to PPID map "chnl_map" 0x0c403000 + 4n (PPID bits 12:0), bus 0 owner table "chnl_owner" 0x0c42a000 + 4n (bits 2:0),
//   observer channels 0x0c4c0000 + 0x20 * APID for EE 0, with the CMD/STATUS/RDATA0 layout of version 7 (BootResetCore.h).
// - Power and volume down are the PMK8850 (SID 0) pon_hlos@1300: RT_STS 0x10, bit 7 power, bit 6 resin (Android: pmic_pwrkey,
//   pmic_resin under c426000.spmi:pmk8850@0:pon_hlos@1300).
// - Volume up is gpio-keys on TLMM GPIO 101, active low (Android: soc/gpio_keys/vol_up, linux,code 115, gpios <tlmm 101 1>). The
//   pins sit 0x1000 apart from 0x0f100000: the downstream pinctrl adds 0x100000 to the devicetree base, and a read at 0x0f0xxxxx
//   hangs the bus (pandora 0130). GPIO_IN_OUT at +4 bit 0.
// Read only, polled every 20 ms as pandora does while a key is down or changed in the last 10 s, every 50 ms after that (a press
// shorter than 50 ms is the only one that can be missed): sheng's interrupt path (PDC pin 1 to the GIC through armcpu_spi_attach)
// is not mapped on wuji yet. The only stores are observer EXT_READL commands.
// b10: a power report is held at least kPowerMinMs (physical presses and sheng_buttons_press alike), the iOS form of sheng's macOS
// 420 ms hold (its ButtonProbe.cpp, PR #154): iOS's IOHIDKeyboardFilter delays Consumer Power from a keyboard-conforming service
// (NativeHidInput's report 2) by kLockKeyDelayMS = 150 ms and drops the press when the release comes inside that delay
// (processLockKeyDelay), so apfs-131's 150 ms synthetic press never reached backboardd. 300 ms leaves SpringBoard a ~150 ms press,
// under its 0.4 s long-press timeout.
// [0] stage (1 mapped, 2 found, 3 polling; negatives: the step that failed), [1] polls, [2] reports, [3] pressed mask,
// [4] power APID, [5] GPIO 101 control word, [6] arbiter version, [7] bus 0 APIDs, [8] last error, [9] failed reads
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
extern "C" {
#include "BootResetCore.h"
void clock_set_calendar_microtime(clock_sec_t secs, clock_usec_t microsecs);   // private to xnu
}

extern "C" {volatile int32_t native_buttons_stats[10];}

namespace {
constexpr uint64_t kCore = 0x0c400000, kChnlMap = 0x0c403000, kChnlOwner = 0x0c42a000, kObsrvr = 0x0c4c0000;
constexpr uint64_t kTlmmGpio101 = 0x0f100000 + 0x1000 * 101;
constexpr uint32_t kV8Min = 0x80000000u, kMaxApids = 8192, kPonPpid = 0x013;
constexpr uint8_t kRtSts = 0x10, kPowerBit = 1u << 7, kResinBit = 1u << 6;
constexpr unsigned kPollMs = 20, kIdlePollMs = 50, kIdleAfterMs = 10000;
// The "still polling" line: every 30 s, the first 20 times only.
constexpr unsigned kBeatMs = 30000, kBeats = 20;
// Report 2 bits (NativeHidInput): 1 Power, 2 Volume Increment, 3 Volume Decrement.
constexpr uint32_t kReportPower = 1u << 1, kReportVolumeUp = 1u << 2, kReportVolumeDown = 1u << 3;
constexpr unsigned kPowerMinMs = 300;

struct Window {IOMemoryMap *map; volatile uint32_t *va;};
Window gCore, gMap, gOwner, gObs, gTlmm;
br_arbiter gArb;
int gPon = -1;
bool gVolumeUp;
void (*volatile gSink)(void *, uint32_t);
void *volatile gSinkContext;

bool mapWindow(Window &w, uint64_t base, uint64_t size) {
    IODeviceMemory *memory = IODeviceMemory::withRange(base, size);
    w.map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    w.va = w.map ? reinterpret_cast<volatile uint32_t *>(w.map->getVirtualAddress()) : nullptr;
    return w.va != nullptr;
}
void fail(int step, int error) {
    native_buttons_stats[8] = error; native_buttons_stats[0] = -step;
    IOLog("wuji buttons: step %d failed (%d)\n", step, error);
}
// Before the first access to each register region, as pandora's keys driver does: name it on the console, so a bus hang leaves
// the name as the last line.
void next(const char *what, uint64_t pa) {IOLog("wuji buttons: next: first read of %s at %#llx\n", what, pa); IOSleep(50);}

// The APID that serves ppid, as pandora picks it: the first mapping, replaced by one EE 0 owns. -1 when there is none.
int findApid(uint32_t ppid, uint32_t count) {
    int found = -1;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t map = gMap.va[i];
        if (!map || (map & 0x1fffu) != ppid) continue;
        if (found < 0 || (gOwner.va[i] & 7u) == gArb.ee) found = (int)i;
    }
    return found;
}

uint32_t pressed() {
    uint32_t mask = 0;
    uint8_t pon = 0;
    if (!br_read8(gObs.va, &gArb, gPon, kRtSts, &pon)) {
        if (pon & kPowerBit) mask |= kReportPower;
        if (pon & kResinBit) mask |= kReportVolumeDown;
    } else {
        native_buttons_stats[9] = native_buttons_stats[9] + 1;
    }
    if (gVolumeUp && !(gTlmm.va[1] & 1u)) mask |= kReportVolumeUp;
    return mask;
}

bool setup() {
    gArb.ee = 0;
    if (!mapWindow(gCore, kCore, 0x1000) || !mapWindow(gMap, kChnlMap, 4 * kMaxApids) || !mapWindow(gOwner, kChnlOwner, 4 * kMaxApids) ||
        !mapWindow(gTlmm, kTlmmGpio101, 0x1000)) {
        fail(1, -12); return false;
    }
    gArb.core = gCore.va;
    next("arbiter core", kCore);
    const uint32_t version = gCore.va[0], count = gCore.va[1] & 0x1fffu;
    native_buttons_stats[6] = (int32_t)version; native_buttons_stats[7] = (int32_t)count;
    if (version < kV8Min || !count || count > kMaxApids) {fail(2, (int)version); return false;}
    if (!mapWindow(gObs, kObsrvr, ((uint64_t)BR_OBS_APID_STRIDE * count + 0xfff) & ~0xfffull)) {fail(3, -12); return false;}
    next("APID map and bus 0 owner table", kChnlMap);
    gPon = findApid(kPonPpid, count);
    native_buttons_stats[4] = gPon;
    if (gPon < 0) {fail(4, -2); return false;}
    uint8_t probe = 0;
    next("PON observer channel", kObsrvr + BR_OBS_APID_STRIDE * (uint64_t)gPon);
    if (const int rc = br_read8(gObs.va, &gArb, gPon, kRtSts, &probe)) {fail(5, rc); return false;}
    // GPIO 101 must be a GPIO input: FUNC (bits 5:2) 0, OE (bit 9) off. Otherwise volume up is withheld; the PMIC keys still work.
    next("TLMM GPIO 101", kTlmmGpio101);
    const uint32_t ctl = gTlmm.va[0];
    native_buttons_stats[5] = (int32_t)ctl;
    gVolumeUp = !(ctl & 0x3cu) && !(ctl & 0x200u);
    native_buttons_stats[0] = 2;
    IOLog("wuji buttons: arbiter %#x, %u APIDs, PON APID %d rt %#x, gpio101 ctl %#x (volume up %s); polling every %u ms\n",
          version, count, gPon, probe, ctl, gVolumeUp ? "on" : "withheld", kPollMs);
    return true;
}

// The wall clock from the PMK8850's RTC (SID 0, rtc@6100: "qcom,pmk8350-rtc", Linux rtc-pm8xxx.c: control 0x46 bit 7 running, 0x48..0x4b
// seconds, little-endian), as UniXNU-pudding's scripts/pudding_keys.c reads it. Read only: HLOS may not set this RTC, so it counts from
// the PMIC's last power loss and the difference to UTC is kept beside it. Measured under Android on 2026-12-17 (`date +%s` less
// rtc0/since_epoch); measure again after a full battery drain. wuji-rtc-offset=<seconds>: another one, 0: leave the clock alone.
constexpr uint32_t kRtcPpid = 0x061;
constexpr uint32_t kRtcOffset = 1793692318u;
void clockFromRtc(uint32_t count) {
    uint32_t offset = kRtcOffset;
    (void)PE_parse_boot_argn("wuji-rtc-offset", &offset, sizeof offset);
    if (!offset) return;
    const int apid = findApid(kRtcPpid, count);
    uint8_t control = 0, b[4] = {}, again = 0;
    int rc = apid < 0 ? -2 : br_read8(gObs.va, &gArb, apid, 0x46, &control);
    for (unsigned tries = 0; !rc && tries < 3; tries++) {   // again when the low byte rolled over between the reads
        for (unsigned i = 0; !rc && i < 4; i++) rc = br_read8(gObs.va, &gArb, apid, (uint8_t)(0x48 + i), &b[i]);
        if (!rc) rc = br_read8(gObs.va, &gArb, apid, 0x48, &again);
        if (again == b[0]) break;
    }
    const uint32_t raw = b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
    const uint64_t wall = (uint64_t)raw + offset;
    clock_sec_t was = 0; clock_usec_t us = 0;
    clock_get_calendar_microtime(&was, &us);
    const bool good = !rc && (control & 0x80) && again == b[0] && wall > 1796000000ull && wall < 4102444800ull;
    if (good) clock_set_calendar_microtime((clock_sec_t)wall, 0);
    IOLog("wuji rtc: rc %d control %#x raw %u, clock %llu -> %llu%s\n", rc, control, raw, (unsigned long long)was,
          (unsigned long long)wall, good ? "" : " NOT SET");
}

void buttonsThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "buttons");
    if (!setup()) return;
    clockFromRtc((uint32_t)native_buttons_stats[7]);
    native_buttons_stats[0] = 3;
    uint32_t last = 0;
    unsigned quietMs = 0, beatMs = 0, beats = 0, powerMs = 0;
    for (;;) {
        uint32_t mask = pressed();
        native_buttons_stats[1] = native_buttons_stats[1] + 1;
        if (!(mask & kReportPower) && (last & kReportPower) && powerMs < kPowerMinMs) mask |= kReportPower;   // b10: held to kPowerMinMs
        if (mask) quietMs = 0;
        if (mask != last) {
            quietMs = 0;
            last = mask;
            native_buttons_stats[3] = (int32_t)mask;
            void (*sink)(void *, uint32_t) = __atomic_load_n(&gSink, __ATOMIC_ACQUIRE);
            if (sink) {sink(gSinkContext, mask); native_buttons_stats[2] = native_buttons_stats[2] + 1;}
            IOLog("wuji buttons: pressed %#x (sink %s)\n", mask, sink ? "yes" : "none");
        }
        const unsigned period = quietMs >= kIdleAfterMs ? kIdlePollMs : kPollMs;
        beatMs += period;
        if (beatMs >= kBeatMs) {   // still polling
            beatMs = 0;
            if (beats < kBeats) {
                beats++;
                IOLog("wuji buttons: %d polls, %d reports, %d failed reads\n", native_buttons_stats[1], native_buttons_stats[2], native_buttons_stats[9]);
            }
        }
        IOSleep(period);
        powerMs = (last & kReportPower) ? powerMs + period : 0;
        if (quietMs < kIdleAfterMs) quietMs += period;
    }
}
}  // namespace

extern "C" void native_buttons_set_sink(void (*sink)(void *, uint32_t), void *context) {
    gSinkContext = context;
    __atomic_store_n(&gSink, sink, __ATOMIC_RELEASE);
}

// A synthetic press for unattended tests: the mask (report 2 bits) is held for `ms` milliseconds (power: at least kPowerMinMs), then
// released. Returns false without a sink.
extern "C" bool sheng_buttons_press(uint32_t mask, uint32_t ms) {
    void (*sink)(void *, uint32_t) = __atomic_load_n(&gSink, __ATOMIC_ACQUIRE);
    if (!sink) return false;
    if ((mask & kReportPower) && ms < kPowerMinMs) ms = kPowerMinMs;
    sink(gSinkContext, mask);
    IOSleep(ms);
    sink(gSinkContext, 0);
    native_buttons_stats[2] = native_buttons_stats[2] + 2;
    return true;
}

extern "C" void sheng_buttons_probe(void) {
    unsigned enabled = 0;
    if (!PE_parse_boot_argn("buttons", &enabled, sizeof enabled) || enabled != 1 || native_buttons_stats[0]) return;
    native_buttons_stats[0] = 1;
    thread_t thread = nullptr;
    if (kernel_thread_start(buttonsThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else fail(7, -12);
}

// One PMIC register through this EE's observer channel, for other wuji drivers (TouchProbe.cpp reads the touch avdd switch, PMH0110
// GPIO 8). Only once the buttons thread has mapped the arbiter (stage 2 or later); -1 before, -2 for a PPID with no APID.
extern "C" int wuji_spmi_read8(uint32_t ppid, uint8_t reg, uint8_t *value) {
    if (native_buttons_stats[0] < 2 || !gObs.va || !gMap.va) return -1;
    const int apid = findApid(ppid, (uint32_t)native_buttons_stats[7]);
    if (apid < 0) return -2;
    return br_read8(gObs.va, &gArb, apid, reg, value);
}

// One PMIC register written, as data-a-live's pandora_spmi_write (xnu/patches/0252) does on this SoC: Linux spmi-pmic-arb
// pmic_arb_write_cmd on v8, the read-write channel "chnls" 0x0c900000 + 0x200 * APID (not v7's 0x1000), WDATA0 +0x10, the command
// at +0 (EXT_WRITEL, opcode 0: register << 4, byte count - 1), STATUS +0x08 bit 0 done, bits 1-6 failure. Only for a peripheral
// whose write owner is this EE, as Linux checks. -1 before the arbiter is mapped, -2 no APID, -3 not ours, -4 no mapping,
// -5 failed, -6 timeout.
extern "C" int wuji_spmi_write8(uint32_t ppid, uint8_t reg, uint8_t value) {
    if (native_buttons_stats[0] < 2 || !gObs.va || !gMap.va || !gOwner.va) return -1;
    const int apid = findApid(ppid, (uint32_t)native_buttons_stats[7]);
    if (apid < 0) return -2;
    if ((gOwner.va[apid] & 7u) != gArb.ee) return -3;
    const uint64_t pa = 0x0c900000ull + 0x200ull * (uint64_t)apid;
    Window page{};
    if (!mapWindow(page, pa & ~0xfffull, 0x1000)) return -4;
    volatile uint32_t *ch = page.va + (pa & 0xfffu) / 4;
    ch[0x10 / 4] = value;
    __asm__ volatile("dmb oshst" ::: "memory");
    ch[0] = ((uint32_t)reg << 4) | 0u;
    __asm__ volatile("dsb osh" ::: "memory");
    int rc = -6;
    for (unsigned i = 0; i < 1000; ++i) {
        const uint32_t st = ch[0x08 / 4];
        if (st & 1u) {rc = (st & 0x7eu) ? -5 : 0; break;}
        IODelay(1);
    }
    page.map->release();
    return rc;
}
