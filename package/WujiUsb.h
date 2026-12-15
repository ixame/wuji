// SPDX-License-Identifier: BSD-2-Clause-Patent
// wuji USB (WujiUsb.cpp): bits of the shared boot argument wuji-f that belong to it, and its entry point.
#ifndef WUJI_USB_H
#define WUJI_USB_H
#include <stdint.h>

// wuji-f bit 0x1: USB on. Without it nothing below runs and no register is touched.
#define WUJI_F_USB            0x00000001u
// Sub-options, only looked at with WUJI_F_USB set (bits 12-14 are USB's; only these macros name them). Not 0x10000/0x20000/0x40000:
// those are WujiWifi.c WUJI_F_WIFI_SURVEY/_FW and WujiAudio.h WUJI_F_AUDIO_LOOK, so wuji-f=0x10003 would have made Wi-Fi survey-only too.
// Taken elsewhere: 0x100/0x200/0x800 (WujiUsbXdci.h), 0x400 (WujiAudio.h), 0x80000 and up (DPU, GPU, sleep, audio).
#define WUJI_F_USB_AUDIT      0x00001000u   // read-only survey (GCC USB30_PRIM, DWC3, QSCRATCH, SMMU stream 0x40); no write at all
#define WUJI_F_USB_FAST       0x00002000u   // poll every 1 ms always (default: 1 ms while busy, 10 ms idle, 50 ms with no host)
#define WUJI_F_USB_LIVE_ONLY  0x00004000u   // on each port open start at the console ring's end instead of replaying the boot (896 KiB)

#ifdef __cplusplus
extern "C" {
#endif
// Call once from a thread that may block (LegacyDisplayProbe.cpp native_legacy_display_late_probe). Starts its own kernel thread
// and returns at once; does nothing unless wuji-f has WUJI_F_USB.
void wuji_usb_start(void);
// [0] step (negative: failed there), [1] GSNPSID, [2] GCTL, [3] DCTL, [4] DSTS at the survey, [5] link (1 configured, 2 DTR,
// bits 2 and up: how many times the host opened the port), [6] passes, [7] bytes skipped because the console ring lapped the
// reader while the port was open.
extern volatile uint32_t wuji_usb_stats[8];
#ifdef __cplusplus
}
#endif
#endif
