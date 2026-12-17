// SPDX-License-Identifier: BSD-2-Clause-Patent
// Display standby for wuji (Lenovo TB324ZC, SM8850, Tianma RM693A0 AMOLED in DSI command mode): the board side of GopFramebuffer's
// display power hooks (GopFramebuffer main f39d82b, PR #15: sheng_display_standby_notify / sheng_display_standby_wait_awake, with
// native_legacy_panel_off), modeled on UniXNU-sheng PR #183 (48e6ba4) package/ShengDisplayStandby.{h,cpp}: the same hook names, the
// same pure FSM (sheng_disp_standby_plan), the 500 ms debounce of a screen-off, three failed transitions -> FAULTED, the bounded wait for
// the panel in the present path, the sleep quiesce / wake hooks and the diag rows.
//   disp-standby=0: off: nothing allocated, no thread, every hook returns at once (the default without wuji-f bit 0x20; with it, 2).
//   disp-standby=1: audit: the hooks are counted and logged, DSI0 is read (only the registers the backlight already uses), nothing is sent.
//   disp-standby=2: Stage 1C for this panel: display off and sleep-in on a screen-off, sleep-out and display on before the next frame.
//   disp-standby=3: sheng's Stage 1D (DISP_CC branch clock gating) is not ported: SM8850's MDSS must not be touched (UniXNU device record
//                   pudding.toml: unclocked MDSS top-level reads reset the chip; wuji apfs-108 froze on a display bank read). Taken as 2.
// GopFramebuffer calls notify(true) at the display's logical power state 0 (offline-legacy-pm=1) and at every blank frame of the
// compositor (all layers disabled over black), notify(false) at power state 1 and at the first frame with a surface after a blank, and
// wait_awake before it presents a frame. Which of these fires on iPadOS 27 is counted ("off" / "blank" in the [disp trig] row).
// Differences from sheng, all from the hardware:
//   - one link (DSI0) in command mode, refreshed by the boot loader's DPU autorefresh: no INTF timing engine or DSI engine is paused or
//     reset, and no MDSS, MDP or DISP_CC register is read or written;
//   - the commands go through DSI0's TPG command FIFO with the backlight's register sequence (WujiBacklight.cpp wuji_backlight_fifo_send,
//     from UniXNU-pudding pudding_power_services.cpp pudding_dsi_send_bl) under the backlight's FIFO lock: no command DMA page;
//   - the panel's own sequences, from wuji's Android devicetree (qcom,mdss_dsi_wuji_rm693a0_tianma_dvt2_cmd, timing@0):
//       qcom,mdss-dsi-off-command (dsi_hs_mode) = 39 fe 00 | 05 28, wait 0x50 ms | 05 10, wait 0x32 ms
//       qcom,mdss-dsi-on-command  (dsi_lp_mode) ends 39 fe 00 | 39 fa 01 | 39 c2 08 | 39 35 00 | 39 51 0e 65 | 05 11, wait 0x8c ms |
//                                                    05 29, wait 0x1e ms
//     The off adds 51 00 00 (brightness 0) before display off, so the panel is dark before it stops emitting; the wake sends the tail
//     that matters after a sleep-in (page 0, tearing effect on, brightness, sleep out, display on), first in LP as the devicetree, then
//     twice in HS (the backlight's proven mode): sleep-in keeps the driver IC's registers, the full on-command is for a panel out of
//     reset. The backlight's panel gate is closed before the first command and opened after display on: a brightness asked for while
//     the panel sleeps is kept and written by the wake (the wake writes the kept level, else the last one, never 0);
//   - no DPU vblank interrupt (dpu-vblank), no panel bias rails (ShengPanelPower.cpp), no touch post-wake hook.
// This replaces WujiPower.cpp and xnu patch 0061 (an IOLog sniffer for IOMobileGraphicsFamily's request_power_change, which the family
// drops for a framebuffer without its platform flag) and WujiPower's power-key early wake: the key reaches backboardd through ButtonProbe's
// HID report, and backboardd's next frame wakes the panel through notify(false) / wait_awake.
// The state is allocated (IOMallocZero) only with disp-standby >= 1; the kernel's __DATA holds one pointer.
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <kern/sched_prim.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <libkern/libkern.h>
#include "WujiLog.h"

extern "C" {
// WujiBacklight.cpp (same archive, direct calls): the DSI0 command FIFO, its panel gate, the wake level and DSI0 reads.
int wuji_backlight_fifo_send(const uint32_t *words, unsigned count, uint32_t bytes, bool lowPower);
bool wuji_backlight_panel_sleep(void);
uint32_t wuji_backlight_panel_wake(void);
uint32_t wuji_backlight_wake_level(void);
uint32_t wuji_backlight_dsi0_read(uint32_t reg);
extern volatile int32_t native_backlight_stats[16];
// GopFramebuffer NativeLegacyDisplay.cpp: [8] counts the compositor's blank frames (the blank transfer calls notify(true) right after).
extern volatile uint32_t native_legacy_swapstat[16] __attribute__((weak_import));
}

// ---- Display standby FSM: UniXNU-sheng PR #183 ShengDisplayStandby.h, unchanged ----
enum sheng_disp_standby_mode {
    SHENG_DISP_MODE_OFF     = 0u,
    SHENG_DISP_MODE_AUDIT   = 1u, // Read-only register audit (zero writes)
    SHENG_DISP_MODE_SOFT    = 2u, // Stage 1C: DCS 0x28/0x10 (wuji: the RM693A0 off-command)
    SHENG_DISP_MODE_CLKGATE = 3u, // Stage 1D: not ported on SM8850 (never chosen here)
    SHENG_DISP_MODE_MAX     = 3u,
};
enum sheng_disp_standby_state {
    SHENG_DISP_STATE_AWAKE    = 0u,
    SHENG_DISP_STATE_SLEEPING = 1u,
    SHENG_DISP_STATE_ASLEEP   = 2u,
    SHENG_DISP_STATE_WAKING   = 3u,
    SHENG_DISP_STATE_FAULTED  = 4u,
};
enum sheng_disp_standby_action {
    SHENG_DISP_ACTION_NONE           = 0u,
    SHENG_DISP_ACTION_ENTER_SOFT     = 1u,
    SHENG_DISP_ACTION_ENTER_CLKGATE  = 2u,
    SHENG_DISP_ACTION_EXIT_SOFT      = 3u,
    SHENG_DISP_ACTION_EXIT_CLKGATE   = 4u,
    SHENG_DISP_ACTION_ABORT_TO_AWAKE = 5u,
};
#define SHENG_DISP_STANDBY_MAX_TIMEOUTS 3u
#define SHENG_DISP_STANDBY_DEBOUNCE_MS  500u
struct sheng_disp_standby_decision {
    uint32_t action;
    uint32_t next_state;
};
static inline struct sheng_disp_standby_decision sheng_disp_standby_plan(
    uint32_t mode,
    uint32_t state,
    int want_off,
    int in_system_sleep,
    uint32_t consec_timeouts)
{
    struct sheng_disp_standby_decision d = {SHENG_DISP_ACTION_NONE, state};
    if (state == SHENG_DISP_STATE_FAULTED) {
        return d;
    }
    if (consec_timeouts >= SHENG_DISP_STANDBY_MAX_TIMEOUTS) {
        d.next_state = SHENG_DISP_STATE_FAULTED;
        if (state != SHENG_DISP_STATE_AWAKE) {
            d.action = SHENG_DISP_ACTION_ABORT_TO_AWAKE;
        }
        return d;
    }
    if (mode < SHENG_DISP_MODE_SOFT) {
        // Runtime downgrade from mode 2/3 -> 0/1 while asleep must cleanly wake the display.
        if (state == SHENG_DISP_STATE_ASLEEP || state == SHENG_DISP_STATE_SLEEPING) {
            d.action = SHENG_DISP_ACTION_EXIT_CLKGATE;
            d.next_state = SHENG_DISP_STATE_WAKING;
        }
        return d;
    }
    const int target_sleep = (want_off || in_system_sleep) ? 1 : 0;
    if (target_sleep) {
        if (state == SHENG_DISP_STATE_AWAKE) {
            d.action = (mode >= SHENG_DISP_MODE_CLKGATE) ? SHENG_DISP_ACTION_ENTER_CLKGATE
                                                         : SHENG_DISP_ACTION_ENTER_SOFT;
            d.next_state = SHENG_DISP_STATE_SLEEPING;
        }
    } else {
        if (state == SHENG_DISP_STATE_ASLEEP || state == SHENG_DISP_STATE_SLEEPING) {
            d.action = (mode >= SHENG_DISP_MODE_CLKGATE) ? SHENG_DISP_ACTION_EXIT_CLKGATE
                                                         : SHENG_DISP_ACTION_EXIT_SOFT;
            d.next_state = SHENG_DISP_STATE_WAKING;
        }
    }
    return d;
}

namespace {
// Every string kept out of the kernel's full __TEXT (WujiLog.h): DC("text") is a constant in __DATA_CONST.
#define DC(literal) ([]() -> const char * { \
    static const char wuji_standby_text[] __attribute__((section("__DATA_CONST,__const"))) = literal; \
    return wuji_standby_text; \
}())

constexpr uint32_t kModeMax = SHENG_DISP_MODE_SOFT;   // modes 0..2 on wuji
constexpr uint32_t kMaxLevel = 0xfff;
// Pause after a "next:" line before the access it names: longer than the console's flush to disk (about once a second).
// wuji: 1200 ms before the first DCS command of a boot was a bring-up pause (a hang right after it names the access); it made the
// first screen-off of every boot take 1.3 s and a power press during it wait for that (wujistore-arm64-1: press 262.49 s, panel on
// 263.23 s). The log line stays; 50 ms lets it reach the log.
constexpr unsigned kNextMs = 50;
// The worker re-plans at least this often while idle (every wait is bounded); the present path waits for a wake this long at most
// (sheng: 1500 ms); a system sleep waits for the standby this long at most (sheng: 500 ms).
constexpr unsigned kIdleMs = 2000, kWaitAwakeMs = 1500, kQuiesceMs = 500;
enum {kDiagRows = 3};

// Snapshot for the diag rows (wuji's subset of sheng_disp_standby_audit: DSI0 only, no DISP_CC/MDP/DSI1, no vblank).
struct Audit {
    uint32_t requested_mode, active_mode;
    int32_t stage;          // 0 off, 1 set up, 2 sampled, 3 worker running, <0 setup error
    uint32_t mmio_ready;    // 1: the backlight published and DSI0 is in command mode (CTRL & 5 == 5)
    uint32_t samples;
    uint32_t dsi_ctrl, dsi_dma_ctrl, dsi_intr, dsi_390;
    // GopFramebuffer's hooks: screen-offs (of them after a blank frame), screen-ons, waits in the present path that blocked, timed out.
    uint32_t notify_off, notify_blank, notify_on, wait_slow, wait_timeouts;
    uint32_t fsm_state, sleeps, wakes, dcs_tx_ok, dcs_tx_fail, wake_retries, consec_timeouts;
    int32_t last_err;
    uint32_t last_sleep_ms, last_wake_ms;
};

struct StandbyState {
    IOLock *lock;
    // Worker coordination (protected by lock; thread_wakeup on &workEvent / &awakeEvent).
    uint32_t mode;          // runtime active mode (0..2)
    uint32_t state;         // sheng_disp_standby_state
    bool wantOff;
    bool inSystemSleep;
    bool active;
    bool workerStarted;
    bool firstDcsSent;
    uint64_t offRequestedAt;
    uint32_t workEvent;
    uint32_t awakeEvent;
    volatile uint32_t waitNeeded;   // sheng's gStandbyWaitNeeded: the present path must wait for the panel
    uint32_t lastBlank;             // native_legacy_swapstat[8] at the last notify
    Audit audit;
    Audit cachedRow;
};

// The kernel's __DATA is full: one pointer.
StandbyState *volatile gState;

uint32_t msSince(uint64_t startAbs) {
    uint64_t ns = 0;
    const uint64_t now = mach_absolute_time();
    if (now > startAbs) absolutetime_to_nanoseconds(now - startAbs, &ns);
    const uint64_t ms = ns / 1000000ull;
    return ms > 0xffffffffull ? 0xffffffffu : (uint32_t)ms;
}

uint64_t deadlineIn(unsigned ms) {
    uint64_t abs = 0;
    nanoseconds_to_absolutetime((uint64_t)ms * NSEC_PER_MSEC, &abs);
    return mach_absolute_time() + abs;
}

uint32_t blankFrames() {return &native_legacy_swapstat ? native_legacy_swapstat[8] : 0u;}

bool dsiReady() {return native_backlight_stats[0] >= 3 && ((uint32_t)native_backlight_stats[3] & 5u) == 5u;}

void sampleAuditLocked(StandbyState *st) {
    Audit &a = st->audit;
    a.active_mode = st->mode;
    a.fsm_state = st->state;
    a.mmio_ready = dsiReady() ? 1u : 0u;
    if (a.mmio_ready) {
        a.dsi_ctrl = wuji_backlight_dsi0_read(0x4u);
        a.dsi_dma_ctrl = wuji_backlight_dsi0_read(0x3cu);
        a.dsi_intr = wuji_backlight_dsi0_read(0x110u);
        a.dsi_390 = wuji_backlight_dsi0_read(0x390u);
    }
    ++a.samples;
    if (a.stage == 1) a.stage = 2;
}

// One DCS write through DSI0's command FIFO, packed as downstream dsi_ctrl_hw_cmn_kickoff_fifo_command packs it: header word
// data0 | data1 << 8 | (vc << 6 | dtype) << 16 | long << 30 | last << 31; a short write (05, no parameter) has a zero pad word, a long
// write (39, up to 4 bytes) its payload padded with 0xff; DMA_CMD_LENGTH the padded byte count; LP mode on request.
bool dcs(StandbyState *st, uint8_t b0, uint8_t b1, uint8_t b2, unsigned length, bool lowPower) {
    uint32_t words[2] = {0u, 0u};
    uint32_t bytes;
    if (length == 1) {
        words[0] = 1u << 31 | 0x05u << 16 | b0;
        bytes = 4;
    } else {
        words[0] = 1u << 31 | 1u << 30 | 0x39u << 16 | length;
        words[1] = (length == 2 ? 0xffff0000u : 0xff000000u | (uint32_t)b2 << 16) | (uint32_t)b1 << 8 | b0;
        bytes = 8;
    }
    if (!st->firstDcsSent) {   // the first panel command of this boot (the backlight has only sent 0x51 so far)
        st->firstDcsSent = true;
        WUJI_LOG("wuji disp standby: next: first panel DCS command (%02x) through DSI0's command FIFO\n", b0);
        IOSleep(kNextMs);
    }
    const int sent = wuji_backlight_fifo_send(words, 2, bytes, lowPower);
    if (sent > 0) {
        ++st->audit.dcs_tx_ok;
        return true;
    }
    ++st->audit.dcs_tx_fail;
    st->audit.last_err = -(int32_t)(0x100 + b0 + (sent < 0 ? 0x1000 : 0));
    WUJI_LOG("wuji disp standby: DCS %02x %s(%s)\n", b0, lowPower ? DC("lp ") : DC(""), sent < 0 ? DC("no DSI0") : DC("timed out"));
    return false;
}
bool dcsShort(StandbyState *st, uint8_t command, bool lowPower) {return dcs(st, command, 0, 0, 1, lowPower);}
bool dcsLong2(StandbyState *st, uint8_t command, uint8_t value, bool lowPower) {return dcs(st, command, value, 0, 2, lowPower);}
// bl-inverted-dbv: high byte first (WujiBacklight.cpp sendLevel).
bool dcsBrightness(StandbyState *st, uint32_t level, bool lowPower) {
    return dcs(st, 0x51, (uint8_t)(level >> 8), (uint8_t)level, 3, lowPower);
}

// The tail of the panel's on-command (devicetree, LP first): page 0, tearing effect on, brightness, sleep out, 140 ms, display on, 30 ms.
// The backlight's gate opens after display on; a different level kept after the one read here is written then (HS, as the backlight).
bool wakeOnce(StandbyState *st, bool lowPower) {
    uint32_t level = wuji_backlight_wake_level();
    if (!dcsLong2(st, 0xfe, 0x00, lowPower) || !dcsLong2(st, 0x35, 0x00, lowPower) || !dcsBrightness(st, level, lowPower) ||
        !dcsShort(st, 0x11, lowPower)) return false;
    IOSleep(140);
    if (!dcsShort(st, 0x29, lowPower)) return false;
    const uint32_t late = wuji_backlight_panel_wake();
    if ((late >> 31) && (late & kMaxLevel) && (late & kMaxLevel) != level) {
        level = late & kMaxLevel;
        (void)dcsBrightness(st, level, false);
    }
    IOSleep(30);
    return true;
}

// Always ends with the backlight writing directly again, so the panel can never remain dark by this file's hand.
bool executeExitStandby(StandbyState *st) {
    const uint64_t t0 = mach_absolute_time();
    bool ok = false;
    for (unsigned attempt = 0; attempt < 3 && !ok; attempt++) {
        if (attempt) {
            ++st->audit.wake_retries;
            IOSleep(200);
        }
        ok = wakeOnce(st, attempt == 0);
    }
    if (!ok) (void)wuji_backlight_panel_wake();
    st->audit.last_wake_ms = msSince(t0);
    ++st->audit.wakes;
    return ok;
}

// The panel's off-command (devicetree, HS) after brightness 0: page 0, 51 00 00, display off, 80 ms, sleep in, 50 ms. A command that
// fails part way turns the panel back on before returning false.
bool executeEnterStandby(StandbyState *st) {
    const uint64_t t0 = mach_absolute_time();
    if (!wuji_backlight_panel_sleep()) {   // from here the backlight keeps its levels for the wake
        st->audit.last_err = -20;
        return false;
    }
    bool ok = dcsLong2(st, 0xfe, 0x00, false) && dcsBrightness(st, 0, false) && dcsShort(st, 0x28, false);
    if (ok) {
        IOSleep(80);
        ok = dcsShort(st, 0x10, false);
        if (ok) IOSleep(50);
    }
    if (!ok) {
        (void)executeExitStandby(st);
        return false;
    }
    st->audit.last_sleep_ms = msSince(t0);
    ++st->audit.sleeps;
    return true;
}

void standbyWorkerThread(void *arg, wait_result_t) {
    StandbyState *st = static_cast<StandbyState *>(arg);
    thread_set_thread_name(current_thread(), DC("wuji disp standby"));
    uint64_t debounceAbs = 0;
    nanoseconds_to_absolutetime((uint64_t)SHENG_DISP_STANDBY_DEBOUNCE_MS * NSEC_PER_MSEC, &debounceAbs);

    for (;;) {
        IOLockLock(st->lock);
        uint32_t action = SHENG_DISP_ACTION_NONE;

        for (;;) {
            const bool targetSleep = st->wantOff || st->inSystemSleep;
            const struct sheng_disp_standby_decision d = sheng_disp_standby_plan(
                st->mode, st->state, st->wantOff ? 1 : 0, st->inSystemSleep ? 1 : 0, st->audit.consec_timeouts);

            if (d.action == SHENG_DISP_ACTION_ENTER_SOFT || d.action == SHENG_DISP_ACTION_ENTER_CLKGATE) {
                // Honor 500 ms debounce on screen-off (skip debounce on urgent system WillSleep).
                const uint64_t now = mach_absolute_time();
                if (!st->inSystemSleep && targetSleep && st->offRequestedAt != 0 &&
                    now < st->offRequestedAt + debounceAbs) {
                    assert_wait_deadline(reinterpret_cast<event_t>(&st->workEvent), THREAD_UNINT, st->offRequestedAt + debounceAbs);
                    IOLockUnlock(st->lock);
                    thread_block(THREAD_CONTINUE_NULL);
                    IOLockLock(st->lock);
                    continue;
                }
                st->state = d.next_state;
                __atomic_store_n(&st->waitNeeded, 1u, __ATOMIC_RELEASE);
                action = d.action;
                break;
            }
            if (d.action == SHENG_DISP_ACTION_EXIT_SOFT || d.action == SHENG_DISP_ACTION_EXIT_CLKGATE ||
                d.action == SHENG_DISP_ACTION_ABORT_TO_AWAKE) {
                st->state = d.next_state;
                action = d.action;
                break;
            }
            if (d.next_state == SHENG_DISP_STATE_FAULTED && st->state != SHENG_DISP_STATE_FAULTED) {
                st->state = SHENG_DISP_STATE_FAULTED;
                __atomic_store_n(&st->waitNeeded, 0u, __ATOMIC_RELEASE);
                thread_wakeup(reinterpret_cast<event_t>(&st->awakeEvent));
            }
            assert_wait_deadline(reinterpret_cast<event_t>(&st->workEvent), THREAD_UNINT, deadlineIn(kIdleMs));
            IOLockUnlock(st->lock);
            thread_block(THREAD_CONTINUE_NULL);
            IOLockLock(st->lock);
        }
        IOLockUnlock(st->lock);

        if (action == SHENG_DISP_ACTION_ENTER_SOFT || action == SHENG_DISP_ACTION_ENTER_CLKGATE) {
            const bool ok = executeEnterStandby(st);
            IOLockLock(st->lock);
            if (ok) {
                st->state = SHENG_DISP_STATE_ASLEEP;
                st->audit.consec_timeouts = 0u;
            } else {
                ++st->audit.consec_timeouts;
                st->state = st->audit.consec_timeouts >= SHENG_DISP_STANDBY_MAX_TIMEOUTS
                    ? SHENG_DISP_STATE_FAULTED : SHENG_DISP_STATE_AWAKE;
                __atomic_store_n(&st->waitNeeded, 0u, __ATOMIC_RELEASE);
            }
            sampleAuditLocked(st);
            st->cachedRow = st->audit;
            const uint32_t state = st->state, ms = st->audit.last_sleep_ms;
            const int32_t err = st->audit.last_err;
            thread_wakeup(reinterpret_cast<event_t>(&st->awakeEvent));
            IOLockUnlock(st->lock);
            if (ok) WUJI_LOG("wuji disp standby: panel off (display off, sleep in) in %u ms\n", ms);
            else WUJI_LOG("wuji disp standby: panel off failed (err %d), panel on again, state %u\n", err, state);
        } else if (action == SHENG_DISP_ACTION_EXIT_SOFT || action == SHENG_DISP_ACTION_EXIT_CLKGATE ||
                   action == SHENG_DISP_ACTION_ABORT_TO_AWAKE) {
            const bool ok = executeExitStandby(st);
            IOLockLock(st->lock);
            if (action == SHENG_DISP_ACTION_ABORT_TO_AWAKE) {
                st->state = SHENG_DISP_STATE_FAULTED;
            } else {
                if (ok) {
                    st->audit.consec_timeouts = 0u;
                    st->state = SHENG_DISP_STATE_AWAKE;
                } else {
                    ++st->audit.consec_timeouts;
                    st->state = st->audit.consec_timeouts >= SHENG_DISP_STANDBY_MAX_TIMEOUTS
                        ? SHENG_DISP_STATE_FAULTED : SHENG_DISP_STATE_AWAKE;
                }
            }
            __atomic_store_n(&st->waitNeeded, 0u, __ATOMIC_RELEASE);
            sampleAuditLocked(st);
            st->cachedRow = st->audit;
            const uint32_t state = st->state, ms = st->audit.last_wake_ms, retries = st->audit.wake_retries;
            thread_wakeup(reinterpret_cast<event_t>(&st->awakeEvent));
            IOLockUnlock(st->lock);
            WUJI_LOG("wuji disp standby: panel on %s in %u ms (retries so far %u), state %u\n", ok ? DC("ok") : DC("FAILED"), ms, retries,
                     state);
        }
    }
}

void standbyWaitAwakeSlow(StandbyState *st) {
    if (!st->lock || !st->workerStarted) {
        __atomic_store_n(&st->waitNeeded, 0u, __ATOMIC_RELEASE);
        return;
    }
    const uint64_t deadline = deadlineIn(kWaitAwakeMs);
    bool timedOut = false;
    IOLockLock(st->lock);
    ++st->audit.wait_slow;
    st->wantOff = false;
    st->inSystemSleep = false;
    st->offRequestedAt = 0;
    thread_wakeup(reinterpret_cast<event_t>(&st->workEvent));
    while (st->state != SHENG_DISP_STATE_AWAKE && st->state != SHENG_DISP_STATE_FAULTED) {
        if (mach_absolute_time() >= deadline) {
            timedOut = true;
            ++st->audit.wait_timeouts;
            break;
        }
        assert_wait_deadline(reinterpret_cast<event_t>(&st->awakeEvent), THREAD_UNINT, deadline);
        IOLockUnlock(st->lock);
        thread_block(THREAD_CONTINUE_NULL);
        IOLockLock(st->lock);
    }
    const uint32_t state = st->state;
    IOLockUnlock(st->lock);
    if (timedOut) WUJI_LOG("wuji disp standby: wait_awake timed out in state %u\n", state);
}
}  // namespace

// The late probe (LegacyDisplayProbe.cpp, after the backlight): disp-standby=1 or 2. Without the argument the board default is 2 when
// wuji-f has bit 0x20 (the board's panel sleep switch, as WujiPower had it), else 0: this kernel's PE_parse_boot_argn does not read
// PE_builtin_boot_args and the command line is full, so the same-length wuji-f edit is the switch that costs no command-line bytes.
extern "C" void sheng_display_standby_probe(void) {
    if (__atomic_load_n(&gState, __ATOMIC_ACQUIRE) != nullptr) return;
    unsigned mode = 0;
    uint32_t board = 0;
    if (PE_parse_boot_argn(DC("wuji-f"), &board, sizeof board) && (board & 0x20u)) mode = SHENG_DISP_MODE_SOFT;
    (void)PE_parse_boot_argn(DC("disp-standby"), &mode, sizeof mode);
    if (mode == 0u) return;
    const unsigned asked = mode;
    if (mode > kModeMax) mode = kModeMax;   // Stage 1D (DISP_CC gating) is not ported on SM8850

    StandbyState *st = static_cast<StandbyState *>(IOMallocZero(sizeof(StandbyState)));
    if (!st) return;
    st->audit.requested_mode = asked;
    st->mode = mode;
    st->state = SHENG_DISP_STATE_AWAKE;
    st->lastBlank = blankFrames();
    st->lock = IOLockAlloc();
    if (!st->lock) {
        st->audit.stage = -1;
        __atomic_store_n(&gState, st, __ATOMIC_RELEASE);
        return;
    }
    st->audit.stage = 1;
    IOLockLock(st->lock);
    sampleAuditLocked(st);
    st->cachedRow = st->audit;
    st->active = true;
    IOLockUnlock(st->lock);

    // The panel's commands need the backlight's DSI0 in command mode (WujiBacklight.cpp, backlight=1); without it, audit only.
    if (mode >= SHENG_DISP_MODE_SOFT && !st->audit.mmio_ready) {
        st->mode = SHENG_DISP_MODE_AUDIT;
        st->audit.last_err = -5;
    }
    // The worker runs whenever disp-standby >= 1, so sheng_display_standby_control can switch 1 <-> 2 at run time.
    thread_t thread = nullptr;
    if (kernel_thread_start(standbyWorkerThread, st, &thread) == KERN_SUCCESS) {
        thread_deallocate(thread);
        st->workerStarted = true;
        st->audit.stage = 3;
    } else {
        st->mode = SHENG_DISP_MODE_AUDIT;
        st->audit.last_err = -6;
    }
    __atomic_store_n(&gState, st, __ATOMIC_RELEASE);
    WUJI_LOG("wuji disp standby: disp-standby=%u: mode %u, stage %d, err %d, dsi0 ctrl %x (backlight stage %d)\n", asked, st->mode,
             st->audit.stage, st->audit.last_err, st->audit.dsi_ctrl, native_backlight_stats[0]);
}

// Get (set 0) or set the mode at run time (sheng: kern.unixnu_disp_standby). 0..2 here; a write resets FAULTED.
extern "C" int sheng_display_standby_control(int set, int value) {
    StandbyState *st = __atomic_load_n(&gState, __ATOMIC_ACQUIRE);
    if (!st || !st->lock || !st->active) return -1;
    if (!set) {
        IOLockLock(st->lock);
        const int cur = static_cast<int>(st->mode);
        IOLockUnlock(st->lock);
        return cur;
    }
    if (value < 0 || value > static_cast<int>(kModeMax)) return -2;
    if (value >= static_cast<int>(SHENG_DISP_MODE_SOFT) && (!st->workerStarted || !dsiReady())) return -3;
    IOLockLock(st->lock);
    st->mode = static_cast<uint32_t>(value);
    if (value < static_cast<int>(SHENG_DISP_MODE_SOFT)) {
        st->wantOff = false;
        st->offRequestedAt = 0;
    } else if (st->state == SHENG_DISP_STATE_FAULTED) {
        // Explicit root sysctl write resets faulted state for a fresh test.
        st->audit.consec_timeouts = 0u;
        st->state = SHENG_DISP_STATE_AWAKE;
    }
    thread_wakeup(reinterpret_cast<event_t>(&st->workEvent));
    IOLockUnlock(st->lock);
    return 0;
}

// GopFramebuffer (NativeLegacyDisplay.cpp): the display goes off (power state 0, blank frame) or comes on (power state 1, a frame with a
// surface after a blank). Thread context, never waits for the panel.
extern "C" void sheng_display_standby_notify(bool off) {
    StandbyState *st = __atomic_load_n(&gState, __ATOMIC_ACQUIRE);
    if (!st || !st->lock || !st->workerStarted) return;
    bool changed = false, blank = false;
    IOLockLock(st->lock);
    // A blank frame counts native_legacy_swapstat[8] just before it notifies; a power state does not.
    const uint32_t blanks = blankFrames();
    blank = blanks != st->lastBlank;
    st->lastBlank = blanks;
    if (off) {
        if (!st->wantOff) {
            st->wantOff = true;
            st->offRequestedAt = mach_absolute_time();
            changed = true;
            ++st->audit.notify_off;
            if (blank) ++st->audit.notify_blank;
            thread_wakeup(reinterpret_cast<event_t>(&st->workEvent));
        }
    } else {
        changed = st->wantOff;
        if (changed) ++st->audit.notify_on;
        st->wantOff = false;
        st->offRequestedAt = 0;
        if (st->state != SHENG_DISP_STATE_AWAKE) {
            thread_wakeup(reinterpret_cast<event_t>(&st->workEvent));
        }
    }
    const uint32_t mode = st->mode, offs = st->audit.notify_off;
    IOLockUnlock(st->lock);
    if (changed)
        WUJI_LOG("wuji disp standby: display %s (%s, %u offs), mode %u\n", off ? DC("off") : DC("on"),
                 off ? (blank ? DC("blank frame") : DC("power state 0")) : DC("frame or power state 1"), offs, mode);
}

// GopFramebuffer, before it presents a frame: returns at once unless the panel is (going) asleep; then wakes it and waits for it,
// bounded at 1.5 s.
extern "C" void sheng_display_standby_wait_awake(void) {
    StandbyState *st = __atomic_load_n(&gState, __ATOMIC_ACQUIRE);
    if (__builtin_expect(!st || __atomic_load_n(&st->waitNeeded, __ATOMIC_ACQUIRE) == 0u, 1)) return;
    standbyWaitAwakeSlow(st);
}

// Platform sleep (ShengSleep.cpp on sheng; wuji has none yet): enter the standby before the system sleeps, bounded at 500 ms.
extern "C" void sheng_display_standby_sleep_quiesce(void) {
    StandbyState *st = __atomic_load_n(&gState, __ATOMIC_ACQUIRE);
    if (!st || !st->lock || !st->workerStarted) return;
    const uint64_t deadline = deadlineIn(kQuiesceMs);
    IOLockLock(st->lock);
    if (st->mode < SHENG_DISP_MODE_SOFT || st->state == SHENG_DISP_STATE_FAULTED) {
        IOLockUnlock(st->lock);
        return;
    }
    st->inSystemSleep = true;
    thread_wakeup(reinterpret_cast<event_t>(&st->workEvent));
    while (st->state != SHENG_DISP_STATE_ASLEEP && st->state != SHENG_DISP_STATE_FAULTED) {
        if (mach_absolute_time() >= deadline) break;
        assert_wait_deadline(reinterpret_cast<event_t>(&st->awakeEvent), THREAD_UNINT, deadline);
        IOLockUnlock(st->lock);
        thread_block(THREAD_CONTINUE_NULL);
        IOLockLock(st->lock);
    }
    IOLockUnlock(st->lock);
}

extern "C" void sheng_display_standby_wake_async(void) {
    StandbyState *st = __atomic_load_n(&gState, __ATOMIC_ACQUIRE);
    if (!st || !st->lock || !st->workerStarted) return;
    IOLockLock(st->lock);
    st->inSystemSleep = false;
    if (st->state != SHENG_DISP_STATE_AWAKE) {
        thread_wakeup(reinterpret_cast<event_t>(&st->workEvent));
    }
    IOLockUnlock(st->lock);
}

// Diag rows (sheng's BootDiagExport.c reads them when it has the PR #183 export; row 0 samples DSI0 again).
extern "C" unsigned sheng_display_standby_diag_row(unsigned index, char *row, unsigned size) {
    if (!row || !size || index >= kDiagRows) return 0u;
    StandbyState *st = __atomic_load_n(&gState, __ATOMIC_ACQUIRE);
    if (!st) return 0u;
    Audit a = {};
    if (st->lock) {
        IOLockLock(st->lock);
        if (index == 0u && st->active) {
            sampleAuditLocked(st);
            st->cachedRow = st->audit;
        }
        a = st->active ? st->cachedRow : st->audit;
        IOLockUnlock(st->lock);
    } else {
        a = st->audit;
    }
    int n = 0;
    if (index == 0u) {
        n = snprintf(row, size, DC("[disp standby] req=%u mode=%u st=%d rdy=%u n=%u dsi0 ctrl=0x%x dma=0x%x intr=0x%x r390=0x%x"),
                     a.requested_mode, a.active_mode, a.stage, a.mmio_ready, a.samples, a.dsi_ctrl, a.dsi_dma_ctrl, a.dsi_intr, a.dsi_390);
    } else if (index == 1u) {
        n = snprintf(row, size, DC("[disp pm] fsm=%u slp=%u wk=%u dcs=%u/%u retry=%u to=%u err=%d slp_ms=%u wk_ms=%u"),
                     a.fsm_state, a.sleeps, a.wakes, a.dcs_tx_ok, a.dcs_tx_fail, a.wake_retries, a.consec_timeouts, a.last_err,
                     a.last_sleep_ms, a.last_wake_ms);
    } else {
        n = snprintf(row, size, DC("[disp trig] off=%u blank=%u on=%u wait=%u wait_to=%u"),
                     a.notify_off, a.notify_blank, a.notify_on, a.wait_slow, a.wait_timeouts);
    }
    if (n <= 0) {
        row[0] = '\0';
        return 0u;
    }
    return (unsigned)n >= size ? size - 1u : (unsigned)n;
}
