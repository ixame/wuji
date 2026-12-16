// SPDX-License-Identifier: BSD-2-Clause-Patent
// wuji USB, milestone 2 (WujiUsbXdci.cpp, WujiQcomDwc3.cpp): the tablet as an iPad on the Mac through Apple's own device stack
// (AppleUSBXDCI -> IOUSBDeviceFamily -> AppleUSBDeviceMux -> usbmuxd/lockdownd), as UniXNU-sheng's drivers/QcomDwc3 does on SM8550,
// in the "inherit" mode only: the controller as `fastboot boot` leaves it (clocked, powered, PHYs trained), high speed.
#ifndef WUJI_USB_XDCI_H
#define WUJI_USB_XDCI_H
#include <stdint.h>

// Bits of the shared boot argument wuji-f (uint32). Without WUJI_F_XDCI nothing below runs and no register is touched. It refuses
// to run when WUJI_F_USB (0x1, milestone 1's CDC console, WujiUsb.h) is set too: both would drive the one controller.
#define WUJI_F_XDCI           0x00000100u
// Sub-options, only looked at with WUJI_F_XDCI set (bits no other wuji-f user defines; only these macros name them):
#define WUJI_F_XDCI_DRY       0x00000200u   // checks only: the inherit test and the SMMU plan are logged, nothing is written
#define WUJI_F_XDCI_UTMI      0x00000800u   // dwc3_qcom_select_utmi_clk before Apple's reset (no PIPE clock without the QMP PHY)
// Read by the kernel patches only (0075 runtime mounts, 0076 user trust; they use the literal, as 0071 does for 0x80): UniXNU-sheng's
// AppSync runtime, sheng's appsync=1. Installing from a Mac needs WUJI_F_XDCI too (installation_proxy over lockdownd).
#define WUJI_F_APPSYNC        0x20000000u

#ifdef __cplusplus
extern "C" {
#endif
// Call once from a thread that may block (LegacyDisplayProbe.cpp native_legacy_display_late_probe). Starts its own kernel thread
// and returns at once.
void wuji_usb_xdci_start(void);
// WujiQcomDwc3.cpp. inherit: true when the controller may be handed to Apple's driver (dry: only checked and logged). publish:
// the provider nub, the controller started, the cable reported as a USB host. monitor: bounded periodic log of the link.
bool wuji_qcom_dwc3_inherit(bool dry, bool utmi);
void wuji_qcom_dwc3_publish(void);
void wuji_qcom_dwc3_monitor(void);
// UniXNU-sheng drivers/QcomDwc3/QcomDwc3.cpp:25-36, same layout (BootLog.c prints it as the [usb] rows). wuji uses: [0] stage
// (negative: the step that failed), [1] GSNPSID, [2] [3] [4] hardware parameters 0, 3, 7, [5] GDSCR, [6] CFG_GDSCR, [7] SMMU
// slot | bank << 16, [10] HS_PHY_CTRL after a VBUS change, [11] interrupts, [12] powerOn calls, [13] powerOff calls, [14]
// controllerReset result, [15] DSTS at power on, [16] DCFG [17] GCTL [18] GUSB2PHYCFG after reset, [19] start result, [20] power
// state request result, [21] kext load result, [22]..[31] as sheng's diag, sampled by the monitor.
extern volatile uint32_t native_usb_stats[54];
#ifdef __cplusplus
}
#endif
#endif
