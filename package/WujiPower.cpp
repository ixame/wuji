// SPDX-License-Identifier: BSD-2-Clause-Patent
// Panel sleep for wuji (Lenovo TB324ZC, SM8850, Tianma RM693A0 AMOLED in DSI command mode), boot argument wuji-f bit 0x20 (WujiPower.h).
// Nothing at all happens while the bit is clear: wuji_power_start returns before touching anything and every hook answers "awake".
//
// The trigger is the OS's own display power request. backboardd calls IOMobileFramebufferRequestPowerChange(0) when the screen goes off
// (power key, lock timer) and (1) when it comes back; IOMobileGraphicsFamily's user client handles it in request_power_change
// (kernelcache 24A446, IOMobileGraphicsFamily __text 0xfffffe000a27e42c), which logs "request_power_change fId 17 second_external 0
// powerstate 0/1 fdisplaytype 0" (apfs-100-touch-1/console-wuji.txt: 176.003 off, 176.450 on, 179.224 off, 180.444 on, 319.621 off,
// 320.692 on, each about 170 ms after the power key) and then hands the request to the framebuffer only when the family flag
// fb+0x8c bit 0 is set (slot 241 -> gated slot 365 -> interrupt source -> applyStateRequest, slot 375, which keeps the powered word at
// fb+0x1c10). Only Apple's platform subclass sets that flag; NativeLegacyDisplay does not, so the request ends there with
// kIOReturnUnsupported and no driver ever sees it. The family's log line is the one place it surfaces: xnu patch
// 0061-wuji-display-power-request notes it in IOLog (wuji_display_power_seq / wuji_display_power_word) and wakes this thread.
// powerstate 0 for the internal display (second_external 0, fdisplaytype 0) -> panel off; 1 -> panel on. A power-key press while the panel
// is off wakes it at once (the OS's own request follows about 170 ms later); if the OS does not follow within kWakeHoldMs the panel goes
// off again.
//
// The panel commands are the panel's own, from wuji's Android devicetree (captures/wuji-gpu/wuji.dts, node
// qcom,mdss_dsi_wuji_rm693a0_tianma_dvt2_cmd, timing@0):
//   qcom,mdss-dsi-off-command (state dsi_hs_mode) = 39 fe 00 | 05 28, wait 0x50 ms | 05 10, wait 0x32 ms
//   qcom,mdss-dsi-on-command  (state dsi_lp_mode) ends  ... 39 fe 00 | 39 fa 01 | 39 c2 08 | 39 35 00 | 39 51 0e 65 | 05 11, wait 0x8c ms |
//                                                        05 29, wait 0x1e ms
// The off adds 51 00 00 (brightness 0) before display off, so the panel is dark before it stops emitting. The wake sends only the
// tail that matters after a sleep-in (page 0, tearing effect on, brightness, sleep out, display on): sleep-in keeps the driver IC's
// registers, the full on-command is for a panel just out of reset.
// They go out through DSI0's command DMA FIFO with WujiBacklight.cpp's register sequence (wuji_backlight_fifo_send, itself
// UniXNU-pudding scripts/pudding_power_services.cpp:274-296 pudding_dsi_send_bl), the packet built as the downstream
// dsi_ctrl_hw_cmn_kickoff_fifo_command builds it: header word data0 | data1 << 8 | (vc << 6 | dtype) << 16 | long << 30 | last << 31,
// the payload padded with 0xff, an even number of words in the FIFO (a zero word after a short packet), DMA_CMD_LENGTH the padded byte
// count, LOW_POWER (DMA_CTRL bit 26) for the dsi_lp_mode commands.
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <kern/sched_prim.h>
#include <pexpert/pexpert.h>
#include "WujiLog.h"
#include "WujiPower.h"

extern "C" {
volatile int32_t wuji_power_stats[12];
// ButtonProbe.cpp: [0] stage (3 polling), [2] reports handed to the HID sink, [3] pressed mask (report 2 bit 1 = power).
extern volatile int32_t native_buttons_stats[10] __attribute__((weak_import));
// WujiBacklight.cpp: [0] stage, [1] requests, [2] last level written, [3] DSI0 CTRL at start, [4] DCS writes, [5] DCS timeouts.
extern volatile int32_t wuji_backlight_stats[8] __attribute__((weak_import));
}

namespace {
constexpr uint8_t kDcsShortWrite = 0x05, kDcsLongWrite = 0x39;
constexpr uint32_t kMaxLevel = 0xfff, kDefaultLevel = 0x393;   // DT bl-max-level, brightness-default-level
// The thread waits for the next request this long at most: on, only a power-key hold can expire; off, a power press (about 200 ms long,
// apfs-100) is seen in time.
constexpr unsigned kWaitOnMs = 250, kWaitOffMs = 50;
constexpr unsigned kTouchIdleMs = 100;
// After a power-key wake, the time the OS has to ask for the display (it does in about 170 ms) before the panel goes dark again.
constexpr unsigned kWakeHoldMs = 5000;
constexpr uint32_t kReportPower = 1u << 1;   // ButtonProbe.cpp kReportPower
// Pause after a "next:" line before the access it names: longer than the console's flush to disk (about once a second).
constexpr unsigned kNextMs = 1200;

IOLock *gDsiLock;
uint32_t gFlags;
bool gFirstSent;
volatile bool gOff;
volatile uint32_t gDeferred;   // bit 31: a level is waiting, bits 11:0 the level

// Every string literal kept out of the kernel's full __TEXT (WujiLog.h): DC("text") is a constant in __DATA_CONST.
#define DC(literal) ([]() -> const char * { \
    static const char wuji_power_text[] __attribute__((section("__DATA_CONST,__const"))) = literal; \
    return wuji_power_text; \
}())

uint64_t nowMs() {uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000000;}

// A DCS command with up to 4 parameter bytes: short write (no parameter) or long write, as the devicetree lists them.
bool dcs(uint8_t type, const uint8_t *payload, unsigned length, bool lowPower, const char *what) {
    if (gFlags & WUJI_F_SLEEP_DRY_RUN) {WUJI_LOG("wuji power: dry run: %s\n", what); return true;}
    uint32_t words[2] = {0, 0};
    uint32_t bytes;
    if (type == kDcsShortWrite) {
        // data0 = the command, data1 = 0; last packet, short; the second FIFO word is the pad.
        words[0] = 1u << 31 | (uint32_t)type << 16 | payload[0];
        bytes = 4;
    } else {
        if (!length || length > 4) return false;
        words[0] = 1u << 31 | 1u << 30 | (uint32_t)type << 16 | length;
        uint32_t data = 0xffffffffu;
        for (unsigned i = 0; i < length; i++) data = (data & ~(0xffu << (8 * i))) | (uint32_t)payload[i] << (8 * i);
        words[1] = data;
        bytes = 8;
    }
    if (!gFirstSent) {   // the first DSI0 access of this file, once per boot
        gFirstSent = true;
        WUJI_LOG("wuji power: next: first DCS command (%s) through the backlight's DSI0 FIFO\n", what);
        IOSleep(kNextMs);
    }
    IOLockLock(gDsiLock);   // allocated before the thread's loop starts, never freed
    const int sent = wuji_backlight_fifo_send(words, 2, bytes, lowPower);
    IOLockUnlock(gDsiLock);
    if (sent > 0) wuji_power_stats[3] = wuji_power_stats[3] + 1;
    else wuji_power_stats[4] = wuji_power_stats[4] + 1;
    WUJI_LOG("wuji power: dcs %s %s%s\n", what, lowPower ? DC("(lp) ") : DC(""),
             sent > 0 ? DC("ok") : sent < 0 ? DC("no DSI0") : DC("timed out"));
    return sent > 0;
}

bool dcsShort(uint8_t command, bool lowPower, const char *what) {return dcs(kDcsShortWrite, &command, 1, lowPower, what);}
bool dcsLong2(uint8_t command, uint8_t value, bool lowPower, const char *what) {
    uint8_t p[2];
    p[0] = command; p[1] = value;
    return dcs(kDcsLongWrite, p, 2, lowPower, what);
}
// bl-inverted-dbv: high byte first (WujiBacklight.cpp sendLevel).
bool sendBrightness(uint32_t level, bool lowPower) {
    uint8_t bl[3];
    bl[0] = 0x51; bl[1] = (uint8_t)(level >> 8); bl[2] = (uint8_t)level;
    return dcs(kDcsLongWrite, bl, 3, lowPower, DC("51 brightness"));
}

// The off flag is changed under the FIFO lock, where wuji_power_backlight_begin looks at it: a backlight write is either finished before
// the flag goes up or kept (gDeferred) for the wake. setOn returns, and clears, the level kept while the panel was off.
void setOff() {
    IOLockLock(gDsiLock);
    __atomic_store_n(&gOff, true, __ATOMIC_RELEASE);
    IOLockUnlock(gDsiLock);
}
uint32_t setOn() {
    IOLockLock(gDsiLock);
    __atomic_store_n(&gOff, false, __ATOMIC_RELEASE);
    const uint32_t deferred = __atomic_exchange_n(&gDeferred, 0u, __ATOMIC_ACQ_REL);
    IOLockUnlock(gDsiLock);
    return deferred;
}

// The panel's off-command (devicetree, HS mode) after brightness 0: page 0, 51 00 00, display off, 80 ms, sleep in, 50 ms.
// 1: off; -1: a command timed out after the sequence began (the caller turns the panel back on).
int panelOff() {
    setOff();   // from here the backlight hook keeps its writes for the wake
    if (!dcsLong2(0xfe, 0x00, false, DC("fe 00"))) return -1;
    if (!sendBrightness(0, false)) return -1;
    if (!dcsShort(0x28, false, DC("28 display off"))) return -1;
    IOSleep(80);
    if (!(gFlags & WUJI_F_SLEEP_NO_SLEEP_IN)) {
        if (!dcsShort(0x10, false, DC("10 sleep in"))) return -1;
        IOSleep(50);
    }
    return 1;
}

// The level to light the panel with: the one the backlight kept while the panel was off, else the last one it wrote, never 0 (the off
// wrote 0 to the panel; a 0 kept from a fade-out before the off would leave a woken panel dark until the next brightness request).
uint32_t wakeLevel(uint32_t deferred) {
    if ((deferred >> 31) && (deferred & kMaxLevel)) return deferred & kMaxLevel;
    if (&wuji_backlight_stats && wuji_backlight_stats[0] >= 3 && ((uint32_t)wuji_backlight_stats[2] & kMaxLevel))
        return (uint32_t)wuji_backlight_stats[2] & kMaxLevel;
    return kDefaultLevel;
}

// The tail of the panel's on-command (devicetree, LP mode): page 0, tearing effect on, brightness, sleep out, 140 ms, display on, 30 ms.
// lowPower: the devicetree's dsi_lp_mode (first try); false: HS, the mode WujiBacklight's proven 0x51 writes use (the retries).
bool panelOn(bool lowPower) {
    // Only looked at here: the kept level is taken (setOn) once the panel is back, so a failed try leaves it for the next.
    uint32_t level = wakeLevel(__atomic_load_n(&gDeferred, __ATOMIC_ACQUIRE));
    if (!dcsLong2(0xfe, 0x00, lowPower, DC("fe 00"))) return false;
    if (!dcsLong2(0x35, 0x00, lowPower, DC("35 00 tearing effect on"))) return false;
    if (!sendBrightness(level, lowPower)) return false;
    if (!(gFlags & WUJI_F_SLEEP_NO_SLEEP_IN)) {
        if (!dcsShort(0x11, lowPower, DC("11 sleep out"))) return false;
        IOSleep(140);
    }
    if (!dcsShort(0x29, lowPower, DC("29 display on"))) return false;
    // Back on: the backlight writes directly again. A nonzero level it kept after the one read above is written now (HS, as the backlight).
    const uint32_t late = setOn();
    if ((late >> 31) && (late & kMaxLevel) && (late & kMaxLevel) != level) {level = late & kMaxLevel; (void)sendBrightness(level, false);}
    IOSleep(30);
    WUJI_LOG("wuji power: panel on, brightness 0x%x\n", level);
    return true;
}

// The panel must never stay dark by our hand: a failed on is tried again; false when it still failed (the thread then stops).
// The first try in LP as the devicetree's on-command, the next two in HS (the backlight's proven path), in case LP commands do not get
// through while the boot loader's DPU autorefresh owns the link.
bool forceOn(const char *why) {
    for (unsigned attempt = 0; attempt < 3; attempt++) {
        if (panelOn(attempt == 0)) return true;
        IOSleep(200);
    }
    (void)setOn();   // the backlight writes directly again, whatever the panel's state
    WUJI_LOG("wuji power: panel did not come back (%s)\n", why);
    return false;
}

// The next display power request (wuji_display_power_seq different from seen), or the timeout. Race free: a request noted after the
// check below but before thread_block clears the wait (assert_wait first), one noted before it is caught by the second check.
uint32_t waitRequest(uint32_t seen, unsigned ms) {
    const event_t event = (event_t)(uintptr_t)&wuji_display_power_seq;
    uint32_t seq = __atomic_load_n(&wuji_display_power_seq, __ATOMIC_ACQUIRE);
    if (seq != seen) return seq;
    assert_wait_timeout(event, THREAD_UNINT, ms, NSEC_PER_MSEC);
    seq = __atomic_load_n(&wuji_display_power_seq, __ATOMIC_ACQUIRE);
    if (seq != seen) {
        clear_wait(current_thread(), THREAD_AWAKENED);
        return seq;
    }
    thread_block(THREAD_CONTINUE_NULL);
    return __atomic_load_n(&wuji_display_power_seq, __ATOMIC_ACQUIRE);
}

// A request for the internal display (second_external 0, fdisplaytype 0): 1 on, 0 off; -1 another display's request.
int internalState(uint32_t word) {
    if ((word >> 8) & 0xffffu) return -1;
    return (word & 0xffu) ? 1 : 0;
}

void powerThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), DC("wuji power"));
    // The backlight mapped DSI0 and checked it is in command mode (CTRL: DSI_EN and CMD_MODE_EN) in the late probe, 40 s before.
    if (!&wuji_backlight_stats || wuji_backlight_stats[0] < 3 || ((uint32_t)wuji_backlight_stats[3] & 5u) != 5u) {
        wuji_power_stats[0] = -3;
        WUJI_LOG("wuji power: no DSI0 command mode (backlight stage %d)\n", &wuji_backlight_stats ? wuji_backlight_stats[0] : 0);
        return;
    }
    IOLock *lock = IOLockAlloc();
    if (!lock) {wuji_power_stats[0] = -5; WUJI_LOG("wuji power: no lock\n"); return;}
    __atomic_store_n(&gDsiLock, lock, __ATOMIC_RELEASE);
    wuji_power_stats[0] = 2;
    // Requests made before this thread started (backboardd's first powerstate 1 comes at about 60 s): the last one stands.
    uint32_t seen = __atomic_load_n(&wuji_display_power_seq, __ATOMIC_ACQUIRE);
    bool wantOn = true;
    if (seen) {
        const int state = internalState(wuji_display_power_word);
        if (state >= 0) wantOn = state;
    }
    wuji_power_stats[8] = (int32_t)seen;
    WUJI_LOG("wuji power: following the display's power requests (flags %x%s%s), %u so far, display %s\n", gFlags,
             (gFlags & WUJI_F_SLEEP_DRY_RUN) ? DC(", dry run") : DC(""), (gFlags & WUJI_F_SLEEP_NO_SLEEP_IN) ? DC(", no sleep-in") : DC(""),
             seen, wantOn ? DC("on") : DC("off"));
    const bool buttons = &native_buttons_stats;
    int32_t buttonReports = buttons ? native_buttons_stats[2] : 0;
    uint32_t buttonMask = buttons ? (uint32_t)native_buttons_stats[3] : 0;
    bool off = false, keyWake = false;
    uint64_t holdUntil = 0;
    unsigned otherLogs = 0;
    for (;;) {
        const uint64_t now = nowMs();
        if (now >= holdUntil) holdUntil = 0;
        const bool want = wantOn || holdUntil;
        if (!want && !off) {
            if (keyWake) {
                wuji_power_stats[6] = wuji_power_stats[6] + 1;
                WUJI_LOG("wuji power: the OS did not ask for the display after the power key: panel off again\n");
            } else {
                WUJI_LOG("wuji power: display off requested: panel off\n");
            }
            keyWake = false;
            const int result = panelOff();
            wuji_power_stats[10] = (int32_t)(nowMs() - now);
            if (result > 0) {
                off = true;
                wuji_power_stats[1] = wuji_power_stats[1] + 1;
                wuji_power_stats[11] = 1;
            } else {   // a command failed part way: the panel back on, and no more tries this boot
                (void)forceOn(DC("off failed"));
                wuji_power_stats[0] = -2;
                WUJI_LOG("wuji power: stopped after a failed off\n");
                return;
            }
        } else if (want && off) {
            WUJI_LOG("wuji power: wake by %s\n", wantOn ? DC("the display's power request") : DC("the power key"));
            const bool back = forceOn(wantOn ? DC("request") : DC("power key"));
            wuji_power_stats[10] = (int32_t)(nowMs() - now);
            off = false;
            wuji_power_stats[2] = wuji_power_stats[2] + 1;
            wuji_power_stats[11] = 0;
            if (!back) {wuji_power_stats[0] = -7; return;}
        }
        const uint32_t seq = waitRequest(seen, off ? kWaitOffMs : kWaitOnMs);
        if (seq != seen) {
            const uint32_t word = __atomic_load_n(&wuji_display_power_word, __ATOMIC_ACQUIRE);
            const int state = internalState(word);
            wuji_power_stats[8] = (int32_t)seq;
            if (state >= 0) {
                wuji_power_stats[7] = wuji_power_stats[7] + 1;
                wuji_power_stats[9] = state;
                wantOn = state;
                // The OS's own word ends a power-key hold either way: 1 keeps the panel on, 0 (asked after the key) turns it off now.
                holdUntil = 0;
                keyWake = false;
                WUJI_LOG("wuji power: display power request %u: powerstate %d (fId %u), panel %s\n", seq, state, word >> 24,
                         off ? DC("off") : DC("on"));
            } else if (otherLogs++ < 8) {
                WUJI_LOG("wuji power: request %u for another display (word %x) left alone\n", seq, word);
            }
            seen = seq;
        }
        // A power press: the power bit newly down, or a new report with it down (a press and release between two looks still counts).
        if (buttons && native_buttons_stats[0] == 3) {
            const int32_t reports = native_buttons_stats[2];
            const uint32_t mask = (uint32_t)native_buttons_stats[3];
            const bool pressed = (mask & kReportPower) && (!(buttonMask & kReportPower) || reports != buttonReports);
            buttonReports = reports;
            buttonMask = mask;
            if (pressed && off && !wantOn) {
                wuji_power_stats[5] = wuji_power_stats[5] + 1;
                holdUntil = nowMs() + kWakeHoldMs;
                keyWake = true;
            }
        }
    }
}
}  // namespace

extern "C" bool wuji_power_panel_is_off(void) {return !(gFlags & WUJI_F_SLEEP_DRY_RUN) && __atomic_load_n(&gOff, __ATOMIC_ACQUIRE);}
extern "C" unsigned wuji_power_touch_idle_ms(void) {return wuji_power_panel_is_off() ? kTouchIdleMs : 0u;}
extern "C" int wuji_power_backlight_begin(uint32_t level) {
    IOLock *lock = __atomic_load_n(&gDsiLock, __ATOMIC_ACQUIRE);
    if (!lock) return 0;
    IOLockLock(lock);
    if (!(gFlags & WUJI_F_SLEEP_DRY_RUN) && __atomic_load_n(&gOff, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&gDeferred, 1u << 31 | (level & kMaxLevel), __ATOMIC_RELEASE);
        IOLockUnlock(lock);
        return -1;
    }
    return 1;
}
extern "C" void wuji_power_backlight_end(int held) {if (held > 0) IOLockUnlock(__atomic_load_n(&gDsiLock, __ATOMIC_ACQUIRE));}

// LegacyDisplayProbe.cpp's feature thread ("panel sleep"): needs wuji-f bit 0x20 and the display power hook (xnu patch 0061).
extern "C" void wuji_power_start(void) {
    uint32_t flags = 0;
    if (!PE_parse_boot_argn(DC("wuji-f"), &flags, sizeof flags) || !(flags & WUJI_F_SLEEP) || wuji_power_stats[0]) return;
    gFlags = flags;
    if (!&wuji_display_power_seq || !&wuji_display_power_word) {
        wuji_power_stats[0] = -1;
        WUJI_LOG("wuji power: no display power hook (xnu patch 0061)\n");
        return;
    }
    wuji_power_stats[0] = 1;   // started: 2 once the thread runs
    thread_t thread = nullptr;
    if (kernel_thread_start(powerThread, nullptr, &thread) != KERN_SUCCESS) {wuji_power_stats[0] = -6; WUJI_LOG("wuji power: no thread\n"); return;}
    thread_deallocate(thread);
}
