// SPDX-License-Identifier: BSD-2-Clause-Patent
// The thermal pressure level for iPadOS (wuji-f 0x800000, off by default): UniXNU-sheng 639d6a0 package/ThermalLevel.cpp, the service
// thermalmonitord takes its level from (AppleSMCSensorDispatcher and its user client, Apple's class names, one key mTPL), with wuji's
// changes (WujiThermalLevel.h has the protocol, the inputs and the trips):
//   - no ThermalProbe: the CPU and GPU temperatures are the ones bsd/dev/wuji_cpu.c's thermal look last read (patch 0077,
//     wuji_cpu_thermal_now, every ~100 ms on the governor thread). This file never touches the tsens registers.
//   - iOS units (OSThermalNotification.h: 20 moderate, 30 heavy, 40 trapping), capped at 30 for the first boot; never 50.
//   - iPadOS has no IOPMrootDomain thermal warning path to feed and no platform sleep, so sheng's notifyThermalRootDomain and the
//     sustained-critical "sleeping" admission (both macOS-only there) are left out.
//   - gate wuji-f 0x800000 instead of thermal-level=1 (the command line is full); log lines through WUJI_LOG.
// thermalmonitord (24A446) looks for the service once at its start ("Could not open connection with AppleSMCSensorDispatcher" and no
// retry otherwise), so LegacyDisplayProbe.cpp publishes it at the late probe, before launchd. Its entitlements include
// com.apple.private.smcsensor.user-access and the user client class exception for AppleSMCSensorDispatcherUserClient, so the
// original's initWithTask check below passes unchanged. The AppleSMC kext is not in the 24A446 prelink roots: the names are free.
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOPlatformExpert.h>
#include <libkern/c++/OSSymbol.h>
#include <kern/clock.h>
#include <mach/kmod.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include "WujiLog.h"
#include "WujiThermalLevel.h"

extern kmod_info_t g_kernel_kmod_info;
extern "C" {
// 0077 (bsd/dev/wuji_cpu.c): [0] cpus 0-5, [1] cpus 6-7, [2] GPU in tenths of a degree (INT32_MIN none), [3] looks so far.
extern volatile int32_t wuji_cpu_thermal_now[4] __attribute__((weak_import));
// WujiBattery.cpp (sheng's layout): [0] stage, [4] temperature (0.01 C), [5] flags; charger [10] thermal level.
extern volatile int32_t native_battery_stats[16] __attribute__((weak_import));
extern volatile int32_t native_charger_stats[16] __attribute__((weak_import));
int proc_selfpid(void);
// This file's classes: the build takes the initializer out of __mod_init_func, the probe runs it (sheng's pattern).
void wuji_thermal_level_static_init(void) __asm__("__GLOBAL__sub_I_WujiThermalLevel.cpp");
// 0 off, otherwise the row's st (WujiThermalLevel.h thermal_level_row).
volatile int32_t native_thermal_level_state;
// The value last published (iOS units), for other readers.
volatile uint32_t wuji_thermal_pressure_value;
void wuji_thermal_level_publish(void);
unsigned sheng_thermal_level_row(char *row, unsigned size);   // BootLog.c's hook (sheng's name)
}

namespace {
constexpr uint64_t kMinIntervalNs = 500 * 1000 * 1000ull;   // the daemon asks once a second
constexpr uint32_t kLoggedChanges = 100;                     // a level change is logged, up to this many
IOLock *gLock;
wuji_thermal_state gLevel;
thermal_level_use gUse;
uint64_t gLastAbs, gMinIntervalAbs;
uint32_t gLogged;

// The level now. Called with gLock held; *changed: the level differs from the one before this call.
unsigned currentLevel(bool *changed) {
    const uint64_t now = mach_absolute_time();
    *changed = false;
    if (gLevel.rounds && now - gLastAbs < gMinIntervalAbs) return gLevel.level;
    gLastAbs = now;
    int32_t soc[WUJI_THERMAL_SOC_INPUTS] = {WUJI_THERMAL_NONE, WUJI_THERMAL_NONE, WUJI_THERMAL_NONE};
    uint32_t looks = 0;
    if (&wuji_cpu_thermal_now[0]) {
        looks = (uint32_t)__atomic_load_n(&wuji_cpu_thermal_now[3], __ATOMIC_ACQUIRE);
        for (unsigned i = 0; i < WUJI_THERMAL_SOC_INPUTS; ++i) soc[i] = wuji_thermal_mc_from_tenths(wuji_cpu_thermal_now[i]);
    }
    int32_t batt = WUJI_THERMAL_NONE, charger = WUJI_THERMAL_NONE;
    if (&native_battery_stats[0]) batt = wuji_thermal_batt_mc(native_battery_stats[0], native_battery_stats[5], native_battery_stats[4]);
    if (&native_charger_stats[0]) charger = wuji_thermal_charger(native_charger_stats[10]);
    const uint8_t before = gLevel.level;
    const unsigned level = wuji_thermal_step(&gLevel, soc, looks, batt, charger);
    *changed = level != before;
    __atomic_store_n(&wuji_thermal_pressure_value, wuji_thermal_ios_value(level), __ATOMIC_RELEASE);
    return level;
}

// One line per level change: the new level and value, the inputs it came from, who reads it.
void logChange(unsigned level) {
    if (gLogged >= kLoggedChanges) return;
    gLogged++;
    char inputs[160];
    IOLockLock(gLock);
    wuji_thermal_put_inputs(inputs, 0, sizeof inputs, &gLevel);
    const uint32_t reads = thermal_level_use_reads(&gUse), opens = gUse.opens, refused = gUse.refused;
    IOLockUnlock(gLock);
    WUJI_LOG("wuji thermal: level %u (%s), mTPL %u;%s; reads %u opens %u refused %u\n", level,
             level < 4 ? wuji_thermal_level_name[level] : "?", wuji_thermal_ios_value(level), inputs, reads, opens, refused);
}
}  // namespace

class AppleSMCSensorDispatcher : public IOService {
    OSDeclareDefaultStructors(AppleSMCSensorDispatcher)
public:
    bool publish() {
        setProperty("IOUserClientClass", "AppleSMCSensorDispatcherUserClient");
        registerService();
        return true;
    }
};
OSDefineMetaClassAndStructors(AppleSMCSensorDispatcher, IOService)

class AppleSMCSensorDispatcherUserClient : public IOUserClient {
    OSDeclareDefaultStructors(AppleSMCSensorDispatcherUserClient)
    int32_t pid = 0;

    static IOReturn sCount(OSObject *, void *, IOExternalMethodArguments *args) {
        args->scalarOutput[0] = THERMAL_LEVEL_KEYS;
        IOLockLock(gLock);
        gUse.counts++;
        IOLockUnlock(gLock);
        return kIOReturnSuccess;
    }
    static IOReturn sKeys(OSObject *, void *, IOExternalMethodArguments *args) {
        if (!args->structureOutput) return kIOReturnBadArgument;
        // thermal_level_fill_keys's answer as a table in __DATA_CONST (built on the stack it became a __TEXT,__literal16 constant).
        static const uint32_t keys[THERMAL_LEVEL_SLOTS] __attribute__((section("__DATA_CONST,__const"))) = {THERMAL_LEVEL_KEY_MTPL};
        memcpy(args->structureOutput, keys, sizeof keys);
        IOLockLock(gLock);
        gUse.lists++;
        IOLockUnlock(gLock);
        return kIOReturnSuccess;
    }
    static IOReturn sValues(OSObject *target, void *, IOExternalMethodArguments *args) {
        if (!args->structureOutput) return kIOReturnBadArgument;
        uint32_t values[THERMAL_LEVEL_SLOTS];
        bool changed = false;
        IOLockLock(gLock);
        const unsigned level = currentLevel(&changed);
        thermal_level_fill_values(values, level);
        thermal_level_use_read(&gUse, static_cast<AppleSMCSensorDispatcherUserClient *>(target)->pid);
        IOLockUnlock(gLock);
        if (changed) logChange(level);
        memcpy(args->structureOutput, values, sizeof values);
        return kIOReturnSuccess;
    }
    // The original writes the request's keys to the SMC. There is none: the request is checked, counted and dropped.
    static IOReturn sWrite(OSObject *, void *, IOExternalMethodArguments *args) {
        if (!args->structureInput) return kIOReturnBadArgument;
        IOLockLock(gLock);
        const int good = thermal_level_use_write(&gUse, static_cast<const uint8_t *>(args->structureInput));
        IOLockUnlock(gLock);
        return good ? kIOReturnSuccess : kIOReturnBadArgument;
    }

public:
    // The original's check (AppleSMCSensorDispatcherUserClient::initWithTask): the entitlement must be the boolean true.
    bool initWithTask(task_t task, void *security, UInt32 type) override {
        OSObject *entitlement = copyClientEntitlement(task, THERMAL_LEVEL_ENTITLEMENT);
        const bool entitled = entitlement == kOSBooleanTrue;
        OSSafeReleaseNULL(entitlement);
        if (!entitled) {
            IOLockLock(gLock);
            const uint32_t refused = ++gUse.refused;
            IOLockUnlock(gLock);
            if (refused <= 4) WUJI_LOG("wuji thermal: pid %d refused (no %s)\n", proc_selfpid(), THERMAL_LEVEL_ENTITLEMENT);
            return false;
        }
        if (!IOUserClient::initWithTask(task, security, type)) return false;
        pid = proc_selfpid();
        return true;
    }
    bool start(IOService *provider) override {
        if (!OSDynamicCast(AppleSMCSensorDispatcher, provider) || !IOUserClient::start(provider)) return false;
        setProperty(kIOUserClientDefaultLockingKey, kOSBooleanTrue);   // as the original: one external method at a time
        IOLockLock(gLock);
        const uint32_t opens = ++gUse.opens;
        IOLockUnlock(gLock);
        // log-power is off on wuji's command line, so BootLog's [thermal level] row is not shown: the opens are logged here.
        if (opens <= 4) WUJI_LOG("wuji thermal: open %u by pid %d\n", opens, pid);
        return true;
    }
    IOReturn clientClose() override {
        IOLockLock(gLock);
        gUse.closes++;
        IOLockUnlock(gLock);
        terminate();
        return kIOReturnSuccess;
    }
    // The original's table for selectors 0 to 3: the exact scalar counts and structure sizes, checked by IOUserClient::externalMethod.
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *, OSObject *, void *) override {
        static const IOExternalMethodDispatch methods[THERMAL_LEVEL_SELECTORS] = {
            {&AppleSMCSensorDispatcherUserClient::sCount, 0, 0, 1, 0},
            {&AppleSMCSensorDispatcherUserClient::sKeys, 0, 0, 0, THERMAL_LEVEL_ARRAY_BYTES},
            {&AppleSMCSensorDispatcherUserClient::sValues, 0, 0, 0, THERMAL_LEVEL_ARRAY_BYTES},
            {&AppleSMCSensorDispatcherUserClient::sWrite, 0, THERMAL_LEVEL_WRITE_BYTES, 0, 0},
        };
        if (selector >= THERMAL_LEVEL_SELECTORS) {
            IOLockLock(gLock);
            gUse.unsupported++;
            gUse.last_unsupported = selector;
            IOLockUnlock(gLock);
            return kIOReturnUnsupported;
        }
        return IOUserClient::externalMethod(selector, args, const_cast<IOExternalMethodDispatch *>(&methods[selector]), this, nullptr);
    }
};
OSDefineMetaClassAndStructors(AppleSMCSensorDispatcherUserClient, IOUserClient)

// LegacyDisplayProbe.cpp's late probe, before launchd: with wuji-f 0x800000, register the classes and publish the service.
extern "C" void wuji_thermal_level_publish(void) {
    uint32_t features = 0;
    PE_parse_boot_argn("wuji-f", &features, sizeof features);
    if (!(features & WUJI_F_THERMAL_LEVEL) || native_thermal_level_state) return;
    wuji_thermal_init(&gLevel);
    // Without wuji_cpu's cache (a kernel without 0077) there is nothing to say: the level stays unwritten, as without this file. The
    // thermal look itself starts with the governor (~39.6 s on apfs-132), after this probe (~36 s) and before thermalmonitord (~61 s):
    // until its count moves the SoC inputs read as none (wuji_thermal_step), and with pandora_cpu < 2 it never does.
    if (!&wuji_cpu_thermal_now[0]) {
        native_thermal_level_state = -1;
        WUJI_LOG("wuji thermal: level service not published: no wuji_cpu_thermal_now in this kernel\n");
        return;
    }
    nanoseconds_to_absolutetime(kMinIntervalNs, &gMinIntervalAbs);
    gLock = IOLockAlloc();
    if (!gLock) {native_thermal_level_state = -2; return;}
    // The class names are Apple's. They must be free: the original kext is not in the image, and nothing ran the initializer before.
    static const char kDispatcher[] __attribute__((section("__DATA_CONST,__const"))) = "AppleSMCSensorDispatcher";
    static const char kUserClient[] __attribute__((section("__DATA_CONST,__const"))) = "AppleSMCSensorDispatcherUserClient";
    static const char *const kClassNames[2] = {kDispatcher, kUserClient};
    for (const char *name : kClassNames) {
        const OSSymbol *symbol = OSSymbol::withCString(name);
        const bool taken = symbol && OSMetaClass::getMetaClassWithName(symbol);
        OSSafeReleaseNULL(symbol);
        if (taken) {
            native_thermal_level_state = -12;
            WUJI_LOG("wuji thermal: level service not published: class %s exists\n", name);
            return;
        }
    }
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {native_thermal_level_state = -10; return;}
    wuji_thermal_level_static_init();
    if (OSMetaClass::postModLoad(handle)) {native_thermal_level_state = -11; return;}
    bool changed = false;
    IOLockLock(gLock);
    const unsigned initial = currentLevel(&changed);
    IOLockUnlock(gLock);
    AppleSMCSensorDispatcher *service = OSTypeAlloc(AppleSMCSensorDispatcher);
    if (!service || !service->init()) {
        OSSafeReleaseNULL(service);
        native_thermal_level_state = -2;
        return;
    }
    if (!service->attach(IOService::getPlatform())) {
        service->release();
        native_thermal_level_state = -3;
        return;
    }
    if (!service->start(IOService::getPlatform()) || !service->publish()) {
        service->detach(IOService::getPlatform());
        service->release();
        native_thermal_level_state = -3;
        return;
    }
    native_thermal_level_state = 1;
    service->release();   // the platform's attachment keeps it
    WUJI_LOG("wuji thermal: level service published (cpu0-5, cpu6-7, gpu from wuji_cpu's looks; battery; charger shown only), mTPL only, "
             "iOS units, cap %u; now %u (%s), thermal looks so far %d\n", WUJI_THERMAL_IOS_CAP, wuji_thermal_ios_value(initial),
             initial < 4 ? wuji_thermal_level_name[initial] : "?", (int)wuji_cpu_thermal_now[3]);
}

// The boot log's row (WujiThermalLevel.h thermal_level_row). Returns its length, 0 while the feature is off. The row is read without
// the lock: a number may be one request behind.
extern "C" unsigned sheng_thermal_level_row(char *row, unsigned size) {
    if (!native_thermal_level_state || !row || size < 2) return 0;
    return thermal_level_row(row, size, native_thermal_level_state, &gLevel, &gUse);
}
