// SPDX-License-Identifier: BSD-2-Clause-Patent
// wuji USB, milestone 2 (boot argument wuji-f bit 0x100, WujiUsbXdci.h): the board entry of WujiQcomDwc3.cpp, an adapted copy of
// UniXNU-sheng package/UsbProbe.cpp (QcomDwc3 d4e96f3). The controller's classes register here, after the hardware answered, the way
// a module load would register them (HidInputProbe.cpp and SoftwareAesProbe.cpp do the same deferred metaclass registration).
// Changes against sheng: the wuji-f gate (and the refusal next to milestone 1's CDC console, which drives the same controller), the
// inherit check in place of qcom_dwc3_bring_up, no xHCI load (device role only), a bounded monitor in place of the usb=2 diag loop,
// strings in __DATA_CONST.
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/OSKextLib.h>
#include <pexpert/pexpert.h>
#include <kern/thread.h>
#include "WujiLog.h"
#include "WujiUsbXdci.h"
extern kmod_info_t g_kernel_kmod_info;
extern "C" void wuji_qcom_dwc3_static_init(void) __asm__("__GLOBAL__sub_I_WujiQcomDwc3.cpp");
namespace {
uint32_t gFlags;
const char kXdciKext[] __attribute__((section("__DATA_CONST,__const"))) = "com.apple.driver.AppleUSBXDCI";
void fail(int stage) {
    native_usb_stats[0] = (uint32_t)stage;
    WUJI_LOG("wuji xdci: stopped at stage %d\n", stage);
}
void worker(void *, wait_result_t) {   // UsbProbe.cpp:17-41
    IOSleep(3000);
    const bool dry = gFlags & WUJI_F_XDCI_DRY;
    if (!wuji_qcom_dwc3_inherit(dry, gFlags & WUJI_F_XDCI_UTMI) || dry) {thread_terminate(current_thread()); return;}
    // AppleUSBXDCI has no personality of its own, so nothing has loaded it: its constructors and metaclasses, and those of
    // IOUSBDeviceFamily below it, run on this load.
    const OSReturn loaded = OSKextLoadKextWithIdentifier(kXdciKext);
    native_usb_stats[21] = (uint32_t)loaded;
    WUJI_LOG("wuji xdci: %s load %#x\n", kXdciKext, (unsigned)loaded);
    if (loaded != kOSReturnSuccess && loaded != kOSKextReturnStartStopError) {fail(-9); thread_terminate(current_thread()); return;}
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {fail(-10); thread_terminate(current_thread()); return;}
    wuji_qcom_dwc3_static_init();
    if (OSMetaClass::postModLoad(handle)) {fail(-11); thread_terminate(current_thread()); return;}
    wuji_qcom_dwc3_publish();
    if ((int)native_usb_stats[0] == 12) {
        WUJI_LOG("wuji xdci: Apple's device stack has the controller: on the Mac, ioreg -p IOUSB (05ac:12ab), xcrun devicectl list devices\n");
        wuji_qcom_dwc3_monitor();
    }
    thread_terminate(current_thread());
}
}  // namespace

extern "C" void wuji_usb_xdci_start(void) {   // UsbProbe.cpp:42-47, gated on wuji-f
    static bool started;
    uint32_t flags = 0;
    static const char arg[] __attribute__((section("__DATA_CONST,__const"))) = "wuji-f";
    if (started || !PE_parse_boot_argn(arg, &flags, sizeof flags) || !(flags & WUJI_F_XDCI)) return;
    started = true;
    if (flags & 0x1u) {   // WujiUsb.h WUJI_F_USB: milestone 1's CDC console owns the same controller
        WUJI_LOG("wuji xdci: refused: wuji-f %#x also has bit 0x1 (CDC console); one controller, one driver\n", flags);
        native_usb_stats[0] = (uint32_t)-20;
        return;
    }
    gFlags = flags;
    WUJI_LOG("wuji xdci: start (wuji-f %#x)\n", flags);
    thread_t thread = nullptr;
    if (kernel_thread_start(worker, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else WUJI_LOG("wuji xdci: no thread\n");
}
