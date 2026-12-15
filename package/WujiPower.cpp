// SPDX-License-Identifier: BSD-2-Clause-Patent
// Panel sleep for wuji (Lenovo TB324ZC, SM8850, Tianma RM693A0 AMOLED in DSI command mode), boot argument wuji-f bit 0x20 (WujiPower.h).
// Nothing at all happens while the bit is clear: wuji_power_start returns before touching anything and every hook answers "awake".
//
// What the OS does when the screen goes off (apfs-100-touch-1/console-wuji.txt, a power-key press at 173.972 s and 178.326 s): about
// 1.2 s after the press the compositor presents a blank swap (all layers disabled over black; NativeLegacyDisplay.cpp fills the GOP with
// black and counts it in native_legacy_swapstat[8], "sheng-fb: frame N kind 1"), a second one 0.8 s later, then nothing until the
// screen comes back. The panel itself stays lit at its last brightness: no hardware request reaches the kernel. NativeLegacyDisplay has
// no panel power switch (UniXNU drivers/GopFramebuffer/NativeLegacyDisplay.cpp:1464 "GOP provides no panel power switch"), and how
// IOMobileFramebufferLegacy routes IOMobileFramebufferRequestPowerChange (selector 12, data-a-live xnu/patches/0079-sweet-display-power.patch
// :18) on iPadOS 27 is not known: UniXNU docs/devices/zizhan.md:300 saw only scalar 1, so the display PM callbacks
// (LegacyDisplayProbe.cpp native_legacy_pm_observed, offline-legacy-pm=1) are only logged here, for the next step.
// So the decision is taken from what the display shows, as data-a-live's SweetFramebuffer fades the panel on RequestPowerChange(0)
// (0079-sweet-display-power.patch:44): the last frame presented was blank and nothing has been presented for kOffDelayMs -> the panel
// goes into display off and sleep; any non-blank swap, or a power-key press, brings it back.
//
// The panel commands are the panel's own, from wuji's Android devicetree (captures/wuji-gpu/wuji.dts, node
// qcom,mdss_dsi_wuji_rm693a0_tianma_dvt2_cmd, timing@0):
//   qcom,mdss-dsi-off-command (state dsi_hs_mode) = 39 fe 00 | 05 28, wait 0x50 ms | 05 10, wait 0x32 ms
//   qcom,mdss-dsi-on-command  (state dsi_lp_mode) ends  ... 39 fe 00 ... | 39 51 0e 65 | 05 11, wait 140 ms | 05 29, wait 30 ms
// The wake sends only that tail (page 0, brightness, sleep out, display on): sleep-in keeps the driver IC's registers, the full
// on-command is for a panel just out of reset.
// They go out through DSI0's command DMA FIFO exactly as WujiBacklight.cpp sendLevel (itself UniXNU-pudding
// scripts/pudding_power_services.cpp:274-296 pudding_dsi_send_bl) sends 0x51, with the packet built as the downstream
// dsi_ctrl_hw_cmn_kickoff_fifo_command / dsi_ctrl copy builds it: header word data0 | data1 << 8 | (vc << 6 | dtype) << 16 | last << 31 |
// long << 30, the payload padded with 0xff, an even number of words in the FIFO (a zero word after an odd count), DMA_CMD_LENGTH the
// padded byte count, LOW_POWER (DMA_CTRL bit 26) for the dsi_lp_mode commands.
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOLocks.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include "WujiLog.h"
#include "WujiPower.h"

extern "C" {
volatile int32_t wuji_power_stats[12];
// NativeLegacyDisplay.cpp: [0] swaps validated, [8] blank frames (UniXNU drivers/GopFramebuffer/NativeLegacyDisplay.cpp:315-322).
extern volatile uint32_t native_legacy_swapstat[16] __attribute__((weak_import));
// LegacyDisplayProbe.cpp native_legacy_pm_observed: setPowerState callbacks of the display (stage 3) and their ordinal.
extern volatile uint32_t native_legacy_pm_callbacks __attribute__((weak_import));
extern volatile uint32_t native_legacy_pm_ordinal __attribute__((weak_import));
// ButtonProbe.cpp: [0] stage, [2] reports, [3] pressed mask (report 2 bit 1 = power).
extern volatile int32_t native_buttons_stats[10] __attribute__((weak_import));
// WujiBacklight.cpp: [0] stage, [1] requests, [2] last level written, [3] DSI0 CTRL, [4] DCS writes, [5] DCS timeouts.
extern volatile int32_t wuji_backlight_stats[8] __attribute__((weak_import));
}

namespace {
constexpr uint64_t kDsi0 = 0x9ac0000;
// DSI0 registers (WujiBacklight.cpp / pudding): CTRL, COMMAND_MODE_DMA_CTRL, DMA_CMD_LENGTH, CMD_MODE_DMA_SW_TRIGGER, INT_CTRL,
// TPG main control, TPG command DMA FIFO, the register pudding clears bit 1 of, TPG DMA FIFO reset.
constexpr uint32_t kCtrl = 0x04, kDmaCtrl = 0x3c, kDmaLength = 0x4c, kTrigger = 0x90, kIntCtrl = 0x110, kTpgCtrl = 0x15c, kTpgFifo = 0x17c,
                   kSchedule = 0x390, kTpgReset = 0x1ec;
constexpr uint32_t kDmaLowPower = 1u << 26, kDmaEmbedded = 1u << 28;
constexpr uint8_t kDcsShortWrite = 0x05, kDcsLongWrite = 0x39;
constexpr uint32_t kMaxLevel = 0xfff;
// Off: the last frame blank and no swap for this long (the OS presents its two blank frames 0.8 s apart).
constexpr unsigned kOffDelayMs = 1500;
// Poll period of the thread: on, the decision needs no more; off, a power press (about 200 ms long, apfs-100) is seen in time.
constexpr unsigned kPollOnMs = 100, kPollOffMs = 25;
// The backlight's fade steps come every 16 ms (WujiBacklight.cpp kStepMs): quiet this long means no fade is running.
constexpr unsigned kQuietMs = 100, kQuietMaxMs = 3000;
constexpr unsigned kTouchIdleMs = 100;
// After a power-key wake, the time the OS has to present something before the panel goes dark again (apfs-100: a copied frame takes 0.4 s).
constexpr unsigned kWakeHoldMs = 5000;
constexpr uint32_t kReportPower = 1u << 1;   // ButtonProbe.cpp kReportPower
// Pause after a "next:" line before the access it names: longer than the console's flush to disk (about once a second).
constexpr unsigned kNextMs = 1200;

IOMemoryMap *gMap;
volatile uint32_t *gDsi;
IOLock *gDsiLock;
uint32_t gFlags;
volatile bool gOff;
volatile uint32_t gDeferred;   // bit 31: a level is waiting, bits 11:0 the level

// Every string literal kept out of the kernel's full __TEXT (WujiLog.h): DC("text") is a constant in __DATA_CONST.
#define DC(literal) ([]() -> const char * { \
    static const char wuji_power_text[] __attribute__((section("__DATA_CONST,__const"))) = literal; \
    return wuji_power_text; \
}())

uint32_t rd(uint32_t reg) {return gDsi[reg / 4];}
void wr(uint32_t reg, uint32_t value) {gDsi[reg / 4] = value; __asm__ volatile("dsb sy" ::: "memory");}
uint64_t nowMs() {uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000000;}

// One packet through the command DMA FIFO: WujiBacklight.cpp sendLevel's register sequence (pudding_dsi_send_bl), the FIFO words and
// length given. Called with gDsiLock held. True when the controller reported CMD_DMA_DONE.
bool fifoSend(const uint32_t *words, unsigned count, uint32_t bytes, bool lowPower) {
    wr(kIntCtrl, (rd(kIntCtrl) & 0xeeffffffu) | 1u);
    wr(kTpgCtrl, 0x30006u);
    for (unsigned i = 0; i < count; i++) wr(kTpgFifo, words[i]);
    if (count & 1u) wr(kTpgFifo, 0u);   // the FIFO takes whole pairs of words (downstream kickoff_fifo_command)
    wr(kDmaCtrl, (rd(kDmaCtrl) & 0x2bffffffu) | kDmaEmbedded | (lowPower ? kDmaLowPower : 0u));
    wr(kSchedule, rd(kSchedule) & ~2u);
    wr(kDmaLength, bytes);
    wr(kTrigger, 1u);
    bool done = false;
    for (int i = 0; i < 50000; i++) {
        if (rd(kIntCtrl) & 1u) {done = true; break;}
        IODelay(1);
    }
    wr(kTpgCtrl, 0u);
    wr(kTpgReset, 1u);
    IODelay(1);
    wr(kTpgReset, 0u);
    if (done) wr(kIntCtrl, (rd(kIntCtrl) & 0xeeffffffu) | 1u);
    return done;
}

// A DCS command with up to 3 parameter bytes: short write (no parameter) or long write, as the devicetree lists them.
bool dcs(uint8_t type, const uint8_t *payload, unsigned length, bool lowPower, const char *what) {
    if (gFlags & WUJI_F_SLEEP_DRY_RUN) {WUJI_LOG("wuji power: dry run: %s\n", what); return true;}
    uint32_t words[2] = {0, 0};
    unsigned count, bytes;
    if (type == kDcsShortWrite) {
        // data0 = the command, data1 = 0; last packet, short.
        words[0] = 1u << 31 | (uint32_t)type << 16 | payload[0];
        count = 1; bytes = 4;
    } else {
        if (!length || length > 4) return false;
        words[0] = 1u << 31 | 1u << 30 | (uint32_t)type << 16 | length;
        uint32_t data = 0xffffffffu;
        for (unsigned i = 0; i < length; i++) data = (data & ~(0xffu << (8 * i))) | (uint32_t)payload[i] << (8 * i);
        words[1] = data;
        count = 2; bytes = 8;
    }
    IOLockLock(gDsiLock);   // allocated by attach() before the thread's loop starts, never freed
    const bool done = fifoSend(words, count, bytes, lowPower);
    IOLockUnlock(gDsiLock);
    if (done) wuji_power_stats[3] = wuji_power_stats[3] + 1;
    else wuji_power_stats[4] = wuji_power_stats[4] + 1;
    WUJI_LOG("wuji power: dcs %s %s%s\n", what, lowPower ? DC("(lp) ") : DC(""), done ? DC("ok") : DC("timed out"));
    return done;
}

bool dcsShort(uint8_t command, bool lowPower, const char *what) {return dcs(kDcsShortWrite, &command, 1, lowPower, what);}
bool pageZero(bool lowPower) {uint8_t p[2]; p[0] = 0xfe; p[1] = 0x00; return dcs(kDcsLongWrite, p, 2, lowPower, DC("fe 00"));}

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

// Until WujiBacklight.cpp takes gDsiLock (WujiPower.h), its fades and requests are let finish: its counters still for kQuietMs.
// Returns the milliseconds waited, -1 when it never went quiet.
int waitBacklightQuiet() {
    if (!&wuji_backlight_stats || wuji_backlight_stats[0] < 3) return 0;
    const uint64_t began = nowMs();
    uint64_t still = began;
    int32_t last[3] = {wuji_backlight_stats[1], wuji_backlight_stats[4], wuji_backlight_stats[5]};
    while (nowMs() - began < kQuietMaxMs) {
        IOSleep(10);
        const int32_t now[3] = {wuji_backlight_stats[1], wuji_backlight_stats[4], wuji_backlight_stats[5]};
        if (now[0] != last[0] || now[1] != last[1] || now[2] != last[2]) {
            last[0] = now[0]; last[1] = now[1]; last[2] = now[2];
            still = nowMs();
            continue;
        }
        if (nowMs() - still >= kQuietMs) return (int)(nowMs() - began);
    }
    return -1;
}

// The panel's off-command (devicetree, HS mode): page 0, display off, 80 ms, sleep in, 50 ms. 1: off; 0: nothing sent, the panel is
// untouched and still on (the backlight was busy); -1: a command timed out after the sequence began.
int panelOff() {
    const int quiet = waitBacklightQuiet();
    wuji_power_stats[10] = quiet;
    if (quiet < 0) {
        static unsigned busyLogs;
        if (busyLogs++ < 8) WUJI_LOG("wuji power: backlight never went quiet, panel left on\n");
        return 0;
    }
    if (!pageZero(false)) return -1;
    setOff();   // before 0x28: from here the backlight hook keeps its writes for the wake
    if (!dcsShort(0x28, false, DC("28 display off"))) return -1;
    IOSleep(80);
    if (!(gFlags & WUJI_F_SLEEP_NO_SLEEP_IN)) {
        if (!dcsShort(0x10, false, DC("10 sleep in"))) return -1;
        IOSleep(50);
    }
    return 1;
}

// The tail of the panel's on-command (devicetree, LP mode): page 0, brightness, sleep out, 140 ms, display on, 30 ms. The brightness is
// the one the backlight deferred while the panel was off, else the last one it wrote.
// lowPower: the devicetree's dsi_lp_mode (first try); false: HS, the mode WujiBacklight's proven 0x51 writes use (the retries).
bool sendBrightness(uint32_t level, bool lowPower) {
    // bl-inverted-dbv: high byte first (WujiBacklight.cpp sendLevel).
    const uint8_t bl[3] = {0x51, (uint8_t)(level >> 8), (uint8_t)level};
    return dcs(kDcsLongWrite, bl, 3, lowPower, DC("51 brightness"));
}
bool panelOn(bool lowPower) {
    uint32_t level = 0;
    // Only looked at here: the kept level is taken (setOn) once the panel is back, so a failed try leaves it for the next.
    const uint32_t deferred = __atomic_load_n(&gDeferred, __ATOMIC_ACQUIRE);
    if (deferred >> 31) level = deferred & kMaxLevel;
    else if (&wuji_backlight_stats && wuji_backlight_stats[0] >= 3) level = (uint32_t)wuji_backlight_stats[2] & kMaxLevel;
    if (!pageZero(lowPower)) return false;
    if (level) (void)sendBrightness(level, lowPower);
    if (!(gFlags & WUJI_F_SLEEP_NO_SLEEP_IN)) {
        if (!dcsShort(0x11, lowPower, DC("11 sleep out"))) return false;
        IOSleep(140);
    }
    if (!dcsShort(0x29, lowPower, DC("29 display on"))) return false;
    // Back on: the backlight writes directly again. A level it kept after the one read above is written now (HS, as the backlight).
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
    WUJI_LOG("wuji power: panel did not come back (%s); dsi ctrl %x int %x\n", why, rd(kCtrl), rd(kIntCtrl));
    return false;
}

// DSI0 mapped and checked on this thread, not on the late probe's: the pause after the checkpoint line (longer than the console's
// once-a-second flush to disk, apfs-103 lost its last second) would otherwise hold up the GPU start behind wuji_power_start.
// Until the lock exists, wuji_power_backlight_begin answers 0 and the backlight writes as without this feature.
bool attach() {
    WUJI_LOG("wuji power: next: first read of DSI0 at %#llx\n", kDsi0);
    IOSleep(kNextMs);
    IODeviceMemory *memory = IODeviceMemory::withRange(kDsi0, 0x1000);
    gMap = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    gDsi = gMap ? reinterpret_cast<volatile uint32_t *>(gMap->getVirtualAddress()) : nullptr;
    if (!gDsi) {wuji_power_stats[0] = -3; WUJI_LOG("wuji power: DSI0 not mapped\n"); return false;}
    const uint32_t ctrl = rd(kCtrl);
    if ((ctrl & 5u) != 5u) {wuji_power_stats[0] = -4; WUJI_LOG("wuji power: DSI0 ctrl %x not in command mode\n", ctrl); return false;}
    IOLock *lock = IOLockAlloc();
    if (!lock) {wuji_power_stats[0] = -5; WUJI_LOG("wuji power: no lock\n"); return false;}
    __atomic_store_n(&gDsiLock, lock, __ATOMIC_RELEASE);
    WUJI_LOG("wuji power: watching the display (flags %x%s%s), panel off after %u ms blank\n", gFlags,
             (gFlags & WUJI_F_SLEEP_DRY_RUN) ? DC(", dry run") : DC(""), (gFlags & WUJI_F_SLEEP_NO_SLEEP_IN) ? DC(", no sleep-in") : DC(""),
             kOffDelayMs);
    return true;
}

void powerThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), DC("wuji power"));
    if (!attach()) return;
    wuji_power_stats[0] = 2;
    uint32_t swaps = native_legacy_swapstat[0], blanks = native_legacy_swapstat[8];
    uint32_t swapsAtOff = 0, blanksAtOff = 0;
    uint32_t pmCalls = &native_legacy_pm_callbacks ? native_legacy_pm_callbacks : 0;
    int32_t buttonReports = &native_buttons_stats ? native_buttons_stats[2] : 0;
    bool lastBlank = false, contentSeen = false, off = false;
    uint64_t lastChange = nowMs(), holdUntil = 0;
    unsigned pmLogged = 0;
    for (;;) {
        IOSleep(off ? kPollOffMs : kPollOnMs);
        const uint32_t s = native_legacy_swapstat[0], b = native_legacy_swapstat[8];
        const uint32_t ds = s - swaps, db = b - blanks;
        swaps = s; blanks = b;
        if (db) wuji_power_stats[7] = wuji_power_stats[7] + (int32_t)db;
        // The display's PM callbacks: logged only (the RequestPowerChange route is not known yet), the first 16.
        if (&native_legacy_pm_callbacks && native_legacy_pm_callbacks != pmCalls) {
            pmCalls = native_legacy_pm_callbacks;
            wuji_power_stats[8] = (int32_t)pmCalls;
            wuji_power_stats[9] = (int32_t)native_legacy_pm_ordinal;
            if (pmLogged++ < 16) WUJI_LOG("wuji power: display PM callback %u, ordinal %u, panel %s\n", pmCalls, native_legacy_pm_ordinal, off ? DC("off") : DC("on"));
        }
        // A power press: a new button report with the power bit down.
        bool powerPressed = false;
        if (&native_buttons_stats && native_buttons_stats[0] == 3) {
            const int32_t reports = native_buttons_stats[2];
            if (reports != buttonReports && ((uint32_t)native_buttons_stats[3] & kReportPower)) powerPressed = true;
            buttonReports = reports;
        }
        const uint64_t now = nowMs();
        if (!off) {
            if (ds || db) {
                // A blank swap is validated (ds) and then filled (db), possibly across two polls (the fill writes the whole 16 MB GOP):
                // a change made only of blank fills and their own validations is blank; any other swap shows content. A poll that sees a
                // validation without its fill counts as content and the fill's own poll makes it blank, so ds <= db (not db + 1): a
                // content swap right after a blank in the same poll must not leave the panel to go dark over content.
                lastBlank = db && ds <= db;
                lastChange = now;
            }
            if (!lastBlank || now < holdUntil || now - lastChange < kOffDelayMs) continue;
            WUJI_LOG("wuji power: screen blank for %u ms (%u blank frames, backlight level 0x%x): panel off\n", (unsigned)(now - lastChange),
                     (uint32_t)wuji_power_stats[7], &wuji_backlight_stats ? (uint32_t)wuji_backlight_stats[2] : 0u);
            swapsAtOff = s; blanksAtOff = b;   // anything presented from here on wakes the panel
            lastBlank = false;                 // the next off needs a new blank frame
            const int result = panelOff();
            if (result > 0) {
                off = true;
                contentSeen = false;
                wuji_power_stats[1] = wuji_power_stats[1] + 1;
                wuji_power_stats[11] = 1;
                continue;
            }
            if (result == 0) {   // nothing was sent: try again later while the screen stays blank
                lastBlank = true;
                holdUntil = nowMs() + kWakeHoldMs;
                continue;
            }
            const bool back = forceOn(DC("off failed"));
            if (!back || wuji_power_stats[4]) {wuji_power_stats[0] = -2; WUJI_LOG("wuji power: stopped after a failed off\n"); return;}
            continue;
        }
        // Off: swaps presented since the off that are not blank fills. A blank is validated a moment before it is filled, so content
        // must still be there one poll later.
        const int32_t content = (int32_t)(s - swapsAtOff) - (int32_t)(b - blanksAtOff);
        const bool frameWake = content > 0 && contentSeen;
        contentSeen = content > 0;
        if (!powerPressed && !frameWake) continue;
        WUJI_LOG("wuji power: wake by %s\n", powerPressed ? DC("the power key") : DC("a presented frame"));
        if (powerPressed) wuji_power_stats[5] = wuji_power_stats[5] + 1;
        else wuji_power_stats[6] = wuji_power_stats[6] + 1;
        const bool back = forceOn(powerPressed ? DC("power key") : DC("frame"));
        off = false;
        wuji_power_stats[2] = wuji_power_stats[2] + 1;
        wuji_power_stats[11] = 0;
        if (!back) {wuji_power_stats[0] = -7; return;}
        // A power-key wake the OS does not follow with a frame (the screen still blank) goes off again kWakeHoldMs later; any frame cancels.
        lastChange = nowMs();
        lastBlank = powerPressed && !frameWake;
        holdUntil = lastBlank ? lastChange + kWakeHoldMs : 0;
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

// LegacyDisplayProbe.cpp late probe, after wuji_backlight_start(): needs wuji-f bit 0x20, the display's counters and DSI0 in command mode
// (the backlight's check: CTRL DSI_EN and CMD_MODE_EN).
extern "C" void wuji_power_start(void) {
    uint32_t flags = 0;
    if (!PE_parse_boot_argn(DC("wuji-f"), &flags, sizeof flags) || !(flags & WUJI_F_SLEEP) || wuji_power_stats[0]) return;
    gFlags = flags;
    if (!&native_legacy_swapstat) {wuji_power_stats[0] = -1; WUJI_LOG("wuji power: no display counters\n"); return;}
    wuji_power_stats[0] = 1;   // started: the thread maps DSI0 (attach), then 2 while it runs
    thread_t thread = nullptr;
    if (kernel_thread_start(powerThread, nullptr, &thread) != KERN_SUCCESS) {wuji_power_stats[0] = -6; WUJI_LOG("wuji power: no thread\n"); return;}
    thread_deallocate(thread);
}
