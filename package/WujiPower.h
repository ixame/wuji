// SPDX-License-Identifier: BSD-2-Clause-Patent
// Panel sleep for wuji (WujiPower.cpp), gated on bit 0x20 of the shared boot argument wuji-f. The hooks other wuji files call; every
// one answers "awake / nothing to do" while the bit is clear, so a file that calls them behaves as before.
#ifndef WUJI_POWER_H
#define WUJI_POWER_H
#include <stdint.h>
#include <stdbool.h>

// wuji-f bits read by WujiPower.cpp. 0x20 is this feature's own bit. The two sub-options are provisional high bits (the lead may renumber
// them): 0x01000000 decides and logs but sends no DCS command (dry run); 0x02000000 sends only display off / on (0x28 / 0x29), keeping
// the panel out of sleep mode (no 0x10 / 0x11), for a panel or DPU that does not come back from sleep-in.
#define WUJI_F_SLEEP 0x20u
#define WUJI_F_SLEEP_DRY_RUN 0x01000000u
#define WUJI_F_SLEEP_NO_SLEEP_IN 0x02000000u

#ifdef __cplusplus
extern "C" {
#endif
// LegacyDisplayProbe.cpp native_legacy_display_late_probe, right after wuji_backlight_start(): starts the "wuji power" thread, which
// maps and checks DSI0 itself (the late probe is not held up by its checkpoint pause).
void wuji_power_start(void);
// True while the panel is in display off / sleep-in. For TouchProbe.cpp (poll slower) and WujiBacklight.cpp (defer 0x51 writes).
bool wuji_power_panel_is_off(void);
// How long TouchProbe.cpp's touch loop should sleep per idle turn while the panel is off; 0 while it is on (keep its own timing).
unsigned wuji_power_touch_idle_ms(void);
// WujiBacklight.cpp sendLevel, after the level clamp and around its register sequence (the DSI0 command FIFO is one engine, shared with
// this file's DCS commands):
//     const int held = wuji_power_backlight_begin(level);
//     if (held < 0) return true;              // the panel is off: the level is kept and written when it comes back
//     ... wr(0x110u, ...) through the final `if (done) wr(0x110u, ...)` ...
//     wuji_power_backlight_end(held);
// begin returns 0 while the feature is not running (nothing taken), 1 with the FIFO lock held, -1 when the panel is off (nothing taken).
// The off check is made under the lock, so a write can never slip between this file's display off and its flag. end(held) releases
// only what begin took (a lock allocated between the two calls is never unlocked unowned). Not from interrupt context (IOLock).
int wuji_power_backlight_begin(uint32_t level);
void wuji_power_backlight_end(int held);
// [0] stage (1 started: the thread maps DSI0 after a 1.2 s checkpoint, 2 running, negative: the step that failed), [1] panel offs, [2] panel ons, [3] DCS commands sent, [4] DCS
// timeouts, [5] wakes by the power key, [6] wakes by a presented frame, [7] blank frames seen, [8] display PM callbacks seen,
// [9] last PM ordinal, [10] milliseconds the backlight took to go quiet before the last off, [11] state (0 on, 1 off)
extern volatile int32_t wuji_power_stats[12];
#ifdef __cplusplus
}
#endif
#endif
