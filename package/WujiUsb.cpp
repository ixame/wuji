// SPDX-License-Identifier: BSD-2-Clause-Patent
// wuji USB, milestone 1 (boot argument wuji-f bit 0x1, WujiUsb.h): the primary USB controller (DWC3 3.1 at 0x0a600000) in device
// mode as a USB serial port (CDC ACM, VID 0x1209 PID 0x316d, "Lenovo TB324ZC XNU Debug") that carries the kernel console live: on the
// Mac, /dev/cu.usbmodem* (cat or screen it). Each time a program there opens the port (DTR) it replays the console ring from its
// oldest kept line (the whole boot, up to 896 KiB back) and then follows it; nothing is sent while the port is closed. This is
// how UniXNU-pudding (scripts/pudding_usb.c, Xiaomi 17, SM8850) and data-a-live (wsl/pandora_usb.c, Xiaomi 17 Pro, SM8850) get
// their live logs, with the same core (QcomXnuUsbDebug: WujiUsbCdc.c, WujiUsbDwc3.c, WujiUsbQualify.c,
// WujiUsbBypass.c). The Apple device stack (AppleUSBXDCI, IOUSBDeviceFamily, usbmuxd, idevicesyslog) is milestone 2
// (WujiUsbXdci.cpp, wuji-f 0x100, from UniXNU-sheng's drivers/QcomDwc3): it drives the same controller and refuses to start with 0x1.
//
// Order, as pandora's pu_probe and pu_serial, one kernel thread:
//  1. Survey, reads only, each region named before its first access (TouchProbe.cpp next()): GCC USB30_PRIM (five clocks, BCR,
//     GDSC); only with core and iface clocks running, the power domain up and the reset released, the DWC3 global and device
//     registers twice 100 ms apart (an event count or state that moves means someone still runs it) and QSCRATCH; then the APPS SMMU
//     entry of stream 0x40 and its bank. The eUSB2 PHY (0x88e3000), its NXP repeater (I2C 0x4f) and the QMP PHY (0x88e8000) are not
//     read: their clocks are not ours to check (pandora_usb.c does the same); ABL's fastboot leaves them trained.
//  2. Unless WUJI_F_USB_AUDIT: one physically contiguous, cacheable 52 KiB buffer (DMA arena + core context: no static arrays in the
//     kernel's __DATA), below 4 GiB if possible, and wuji_usb_cdc_init: the module's inherited-state checks, halt, SMMU plan (no write
//     on wuji: stream 0x40 already selects pass-through bank 4, WujiUsbSoc.h), PHY keep-awake and software VBUS, core reset, run.
//  3. A loop that feeds the console ring (osfmk/console/serial_console.c wuji_log_ring) to the transmit ring while the port is
//     open, restarting from the oldest kept line at each open (serve), and serves controller events: 1 ms passes while anything
//     moves, 10 ms when idle, 50 ms after 5 s without a host (no interrupt: the DWC3 IRQ is not ours). Interrupts are masked
//     only inside one pass (bounded by the core's own 10 ms command timeouts).
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include "WujiLog.h"
#include "WujiUsb.h"
#include "WujiUsbCdc.h"

extern "C" {
volatile uint32_t wuji_usb_stats[8];
// osfmk/console/serial_console.c (wuji): every console byte, stamped per line; byte n of the stream at wuji_log_ring[n % 1 MiB].
extern char *volatile wuji_log_ring;
extern uint64_t wuji_log_ring_total;
}

namespace {
// WujiUsbSoc.h's windows (that header is C11; these must stay equal to QUD_GCC_BASE/_BYTES, QUD_DWC3_*, QUD_SMMU_*).
constexpr uint64_t kGcc = 0x00139000, kGccBytes = 0x1000, kDwc = 0x0a600000, kDwcBytes = 0x100000;
constexpr uint64_t kSmmu = 0x15000000, kSmmuBytes = 0x100000;
constexpr uint32_t kSid = 0x40;
constexpr uint64_t kRingBytes = 1024 * 1024;   // serial_console.c WUJI_LOG_RING_BYTES
constexpr uint64_t kRingSlack = 64 * 1024;     // a reader this close to a full lap skips ahead
constexpr uint32_t kClkOff = 1u << 31;

// Every string argument lives in __DATA_CONST too (WujiLog.h: the kernel's __TEXT is full).
#define WUJI_USB_TEXT(name, text) const char name[] __attribute__((section("__DATA_CONST,__const"))) = text
WUJI_USB_TEXT(kWhatGcc, "GCC USB30_PRIM");
WUJI_USB_TEXT(kWhatDwc, "DWC3 global and device registers");
WUJI_USB_TEXT(kWhatSmmu, "APPS SMMU stream table");
WUJI_USB_TEXT(kWhatTakeover, "controller takeover (halt, SMMU plan, PHY keep-awake, VBUS, core reset, run)");
WUJI_USB_TEXT(kAtStart, "at start");
WUJI_USB_TEXT(kLater, "100 ms later");
WUJI_USB_TEXT(kStarted, "started");
WUJI_USB_TEXT(kRefused, "refused");
WUJI_USB_TEXT(kRunning, "running");
WUJI_USB_TEXT(kFailed, "failed");
WUJI_USB_TEXT(kStopped, "stopped");
WUJI_USB_TEXT(kConfigured, "configured the device");
WUJI_USB_TEXT(kNotConfigured, "not configured");
WUJI_USB_TEXT(kOpen, "open");
WUJI_USB_TEXT(kClosed, "closed");
WUJI_USB_TEXT(kOpenNote, "\n[wuji usb: port open %u: replaying console bytes %llu..%llu, then live]\n");
WUJI_USB_TEXT(kSkipNote, "\n[wuji usb: %llu console bytes skipped]\n");

struct Window {IOMemoryMap *map; volatile uint32_t *va;};
Window gGcc, gDwc, gSmmu;
uint32_t gFlags;

bool mapWindow(Window &w, uint64_t base, uint64_t size) {   // TouchProbe.cpp mapWindow
    IODeviceMemory *memory = IODeviceMemory::withRange(base, size);
    w.map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    w.va = w.map ? reinterpret_cast<volatile uint32_t *>(w.map->getVirtualAddress()) : nullptr;
    return w.va != nullptr;
}
uint32_t rd(const Window &w, uint32_t off) {   // TouchProbe.cpp rd
    uint32_t v = w.va[off / 4];
    __asm__ volatile("dmb oshld" ::: "memory");
    return v;
}
// Before the first access to each register region (TouchProbe.cpp next): a bus hang leaves the name as the last line. The long
// pause lets wuji_ufs.c copy the ring to the log file (about once a second) before a hang can stop it.
void next(const char *what, uint64_t pa, unsigned ms) {
    WUJI_LOG("wuji usb: next: first access to %s at %#llx\n", what, pa);
    IOSleep(ms);
}
void fail(int step) {wuji_usb_stats[0] = (uint32_t)-step; WUJI_LOG("wuji usb: step %d failed\n", step);}

// pandora_usb.c pu_dwc3 (offsets from 0xa600000).
void dwcDump(const char *when) {
    WUJI_LOG("wuji usb: dwc3 %s: GSNPSID %08x GCTL %08x GSTS %08x GUSB2PHYCFG %08x GUSB3PIPECTL %08x DCFG %08x DCTL %08x DEVTEN %08x "
             "DSTS %08x DALEPENA %08x GEVNT %08x:%08x size %08x count %08x HWPARAMS0 %08x HWPARAMS3 %08x\n", when,
             rd(gDwc, 0xc120), rd(gDwc, 0xc110), rd(gDwc, 0xc118), rd(gDwc, 0xc200), rd(gDwc, 0xc2c0), rd(gDwc, 0xc700),
             rd(gDwc, 0xc704), rd(gDwc, 0xc708), rd(gDwc, 0xc70c), rd(gDwc, 0xc720), rd(gDwc, 0xc404), rd(gDwc, 0xc400),
             rd(gDwc, 0xc408), rd(gDwc, 0xc40c), rd(gDwc, 0xc140), rd(gDwc, 0xc14c));
    WUJI_LOG("wuji usb: qscratch %s: GENERAL_CFG %08x HS_PHY_CTRL %08x SS_PHY_CTRL %08x PWR_EVNT_IRQ_STAT %08x\n", when,
             rd(gDwc, 0xf8808), rd(gDwc, 0xf8810), rd(gDwc, 0xf8830), rd(gDwc, 0xf8858));
}

// Step 1. Returns 0 when the controller may be taken over.
int survey() {
    if (!mapWindow(gGcc, kGcc, kGccBytes)) return -1;
    next(kWhatGcc, kGcc, 1200);
    // pandora_usb.c pu_clk: core 0x018, iface 0x090, aggr 0x094, utmi 0x02c, sleep 0x028; BCR 0, GDSCR 4, CFG_GDSCR 8.
    const uint32_t core = rd(gGcc, 0x018), iface = rd(gGcc, 0x090), aggr = rd(gGcc, 0x094), utmi = rd(gGcc, 0x02c),
                   sleep = rd(gGcc, 0x028), bcr = rd(gGcc, 0x000), gdscr = rd(gGcc, 0x004), cfg = rd(gGcc, 0x008);
    WUJI_LOG("wuji usb: clocks core %08x iface %08x aggr %08x utmi %08x sleep %08x; BCR %08x GDSCR %08x CFG_GDSCR %08x\n",
             core, iface, aggr, utmi, sleep, bcr, gdscr, cfg);
    // pandora's gate before reading the controller, plus CFG_GDSCR.POWER_UP_COMPLETE (bit 16), which QcomUsbInspectInherited checks.
    if ((core & kClkOff) || (iface & kClkOff) || !(gdscr & (1u << 31)) || !(cfg & (1u << 16)) || (bcr & 1u)) {
        WUJI_LOG("wuji usb: core or iface clock off, power domain off or reset held: the controller is not read (it needs its own "
                 "power-up: GDSC, clocks, eUSB2 PHY and repeater, not in this milestone)\n");
        return -2;
    }
    if (!mapWindow(gDwc, kDwc, kDwcBytes)) return -3;
    next(kWhatDwc, kDwc + 0xc000, 1200);
    dwcDump(kAtStart);
    wuji_usb_stats[1] = rd(gDwc, 0xc120); wuji_usb_stats[2] = rd(gDwc, 0xc110);
    wuji_usb_stats[3] = rd(gDwc, 0xc704); wuji_usb_stats[4] = rd(gDwc, 0xc70c);
    IOSleep(100);
    dwcDump(kLater);
    if (!mapWindow(gSmmu, kSmmu, kSmmuBytes)) return -4;
    next(kWhatSmmu, kSmmu, 1200);   // as the other regions: long enough for wuji_ufs.c to copy the line before a possible hang
    // TouchProbe.cpp smmuDump: the stream match registers and the bank they select (SMMUv2: banks from (1 << (NUMPAGENDXB + 1))
    // pages; GR1 one page in: CBAR n at +4n, CBA2R n at +0x800 + 4n).
    const uint32_t cr0 = rd(gSmmu, 0), idr0 = rd(gSmmu, 0x20), idr1 = rd(gSmmu, 0x24), nsmr = idr0 & 0xffu;
    const uint64_t page = (idr1 & 0x80000000u) ? 0x10000 : 0x1000, banks = page << (((idr1 >> 28) & 7u) + 1);
    WUJI_LOG("wuji usb: smmu sCR0 %#x (USFCFG %u) IDR0 %#x IDR1 %#x sGFSR %#x\n", cr0, (cr0 >> 10) & 1u, idr0, idr1, rd(gSmmu, 0x48));
    bool matched = false;
    for (uint32_t i = 0; i < nsmr && i < 128; i++) {
        const uint32_t smr = rd(gSmmu, 0x800 + 4 * i);
        if (!(smr & 0x80000000u) || ((kSid ^ smr) & ~(smr >> 16) & 0x7fffu)) continue;
        const uint32_t s2cr = rd(gSmmu, 0xc00 + 4 * i), cb = s2cr & 0xffu;
        matched = true;
        if (((s2cr >> 16) & 3u) == 0 && cb < (idr1 & 0xffu) && banks + (cb + 1) * page <= kSmmuBytes) {
            const uint32_t o = (uint32_t)(banks + cb * page);
            WUJI_LOG("wuji usb: smmu sid %#x: SMR %u = %#x S2CR %#x -> bank %u cbar %#x cba2r %#x sctlr %#x fsr %#x\n", kSid, i, smr,
                     s2cr, cb, rd(gSmmu, (uint32_t)page + 4 * cb), rd(gSmmu, (uint32_t)page + 0x800 + 4 * cb), rd(gSmmu, o),
                     rd(gSmmu, o + 0x58));
        } else {
            WUJI_LOG("wuji usb: smmu sid %#x: SMR %u = %#x S2CR %#x\n", kSid, i, smr, s2cr);
        }
    }
    if (!matched) WUJI_LOG("wuji usb: smmu sid %#x: no stream match (the core claims a free one: WujiUsbBypass.c)\n", kSid);
    return 0;
}

void status(const char *when) {
    qcom_usb_debug_status s;
    bzero(&s, sizeof s);
    wuji_usb_cdc_get_status(&s);
    WUJI_LOG("wuji usb: serial %s: phase %u error %u core %d qcom %u restore %u dma mode %u lease %u at %#llx width %u hwparams0 %#x; "
             "smmu result %u stage %u bank %u slot %u smr %#llx s2cr %#llx; vbus %u/%#x phy %u/%u; polls %u traces %u last %u "
             "%#x/%#x; queued %llu dropped %llu io failed %u\n", when, s.phase, s.error, s.core_result, s.qcom_result,
             s.restore_result, s.dma_mode, s.dma_lease_active, s.dma_pa, s.dma_address_width, s.hwparams0, s.domain_result,
             s.domain_stage, s.domain_bank, s.domain_slot, s.domain_last_address, s.domain_last_expected, s.vbus_owned, s.vbus_saved,
             s.phy_owned, s.phy_applied, s.poll_calls, s.traces, s.last_trace, s.trace_a, s.trace_b, s.transport_pending, s.dropped,
             s.io_failed);
}

// Step 2: the arena (DMA + context), below 4 GiB first (the DWC3's address width is only known from GHWPARAMS0; the core checks it).
IOBufferMemoryDescriptor *gArena;
bool arena(wuji_usb_cdc_platform &p) {
    const uint64_t masks[2] = {0x00000000fffff000ULL, 0x0000000ffffff000ULL};
    for (uint64_t mask : masks) {
        gArena = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
            (IOOptionBits)kIODirectionInOut | (IOOptionBits)kIOMemoryPhysicallyContiguous, WUJI_USB_ARENA_BYTES, mask);
        if (gArena) break;
    }
    if (!gArena) return false;
    IOByteCount length = 0;
    p.arena = gArena->getBytesNoCopy();
    p.arena_pa = gArena->getPhysicalSegment(0, &length, kIOMemoryMapperNone);
    WUJI_LOG("wuji usb: arena %p pa %#llx contiguous %llu of %u bytes\n", p.arena, p.arena_pa, (unsigned long long)length,
             WUJI_USB_ARENA_BYTES);
    // Never released: a core that failed to stop may still write it (QcomXnuUsbDebug's static arena rule).
    return p.arena && p.arena_pa && length >= WUJI_USB_ARENA_BYTES;
}

void linkReport(uint32_t &last) {
    wuji_usb_cdc_link l;
    wuji_usb_cdc_get_link(&l);
    const uint32_t now = (l.configured ? 1u : 0u) | (l.dtr ? 2u : 0u) | (l.opens << 2);
    wuji_usb_stats[5] = now;
    if (now == last) return;
    last = now;
    WUJI_LOG("wuji usb: host %s, port %s, opened %u times (events %u commands %u last %#x queued %u failed %d)\n",
             l.configured ? kConfigured : kNotConfigured, l.dtr ? kOpen : kClosed, l.opens, l.events, l.commands,
             l.last_event, l.queued, l.failed);
}

// Where a replay starts: as far back as the lap check in serve() leaves room for, moved up to the first line start found in the
// next 4 KiB of what the writers have finished storing ([from, done)); byte 0 is a line start.
uint64_t replayFrom(const char *ring, uint64_t total, uint64_t done) {
    constexpr uint64_t window = kRingBytes - 2 * kRingSlack;
    if (total <= window) return 0;
    const uint64_t from = total - window;
    for (uint64_t at = from; at < done && at - from < 4096; at++)
        if (ring[at % kRingBytes] == '\n') return at + 1;
    return from;
}

// Step 3. Never returns while the core runs.
// The console ring is the bounded store of early output: nothing goes to the port until the host opens it (DTR, which is when a
// program on the Mac holds the tty; what arrives before that is thrown away there), and each new open (a DTR rising edge,
// counted by WujiUsbCdc.c core_trace) starts again from the oldest line the ring keeps (up to 896 KiB back), behind a marker
// line. So `stty -f` followed by `cat` (two opens) gets the whole boot in cat. The writers are never waited for: they only add to
// the ring (serial_console.c), and this thread reads it.
void serve() {
    const char *ring = nullptr;
    uint64_t pos = 0, seen = 0, skipped = 0;
    uint32_t link = ~0u, hot = 0, passes = 0, quiet = 0, opens = 0;
    char note[96];                  // a marker line for the host, sent whole before any further console byte
    size_t noteBytes = 0, noteSent = 0;
    const bool fast = gFlags & WUJI_F_USB_FAST, live = gFlags & WUJI_F_USB_LIVE_ONLY;
    for (;;) {
        if (!ring && (ring = wuji_log_ring) != nullptr) {
            const uint64_t total = __atomic_load_n(&wuji_log_ring_total, __ATOMIC_ACQUIRE);
            pos = live ? total : replayFrom(ring, total, 0);
            seen = pos;   // the first pass only takes the total; bytes go out from the second
            WUJI_LOG("wuji usb: console ring at %p, %llu bytes so far, sending from %llu\n", ring, total, pos);
        }
        // Writers add to the total before they store their bytes (serial_console.c wuji_log_ring_raw): send only up to the total
        // seen one pass earlier, by when those stores are done. A reader the writers are about to lap skips ahead.
        const uint64_t end = seen;
        const uint64_t total = ring ? __atomic_load_n(&wuji_log_ring_total, __ATOMIC_ACQUIRE) : 0;
        uint32_t dtr = 0;
        const uint32_t opened = wuji_usb_cdc_opens(&dtr);
        if (ring && opened != opens) {
            // The marker's leading newline also ends a part line an earlier open left in the transmit ring.
            pos = live ? (end > pos ? end : pos) : replayFrom(ring, total, end);
            const int n = snprintf(note, sizeof note, kOpenNote, opened, pos, end);
            noteBytes = n > 0 ? ((size_t)n < sizeof note ? (size_t)n : sizeof note - 1) : 0;
            noteSent = 0;
            if (noteBytes > 1) WUJI_LOG("%s", note + 1);
        }
        opens = opened;
        if (ring && dtr && total - pos > kRingBytes - kRingSlack) {   // with the port closed the next open repositions anyway
            const uint64_t to = total - kRingBytes / 2;
            skipped += to - pos;
            wuji_usb_stats[7] = (uint32_t)skipped;
            const int n = snprintf(note, sizeof note, kSkipNote, to - pos);
            noteBytes = n > 0 ? ((size_t)n < sizeof note ? (size_t)n : sizeof note - 1) : 0;
            noteSent = 0;
            pos = to;
        }
        if (noteSent < noteBytes) noteSent += wuji_usb_cdc_write(note + noteSent, noteBytes - noteSent);
        const uint64_t before = pos;
        const int events = wuji_usb_cdc_service(ring, kRingBytes, &pos, noteSent < noteBytes || end < pos ? pos : end);
        seen = total;
        if (events < 0) {
            fail(10);
            status(kFailed);
            WUJI_LOG("wuji usb: stop %d\n", wuji_usb_cdc_stop());
            status(kStopped);
            return;
        }
        wuji_usb_stats[6] = ++passes;
        if (events > 0 || pos != before) hot = 256;
        if (passes % 100 == 0) {
            linkReport(link);
            quiet = (link & 1u) ? 0 : quiet + 1;
        }
        if (passes == 1000 || passes % 30000 == 0) status(kRunning);
        unsigned ms = 10;
        if (fast || hot) {ms = 1; if (hot) hot--;}
        else if (quiet > 5) ms = 50;    // no configured host for ~5 s of passes: unplugged, or a charger
        IOSleep(ms);
    }
}

void worker(void *, wait_result_t) {
    wuji_usb_stats[0] = 1;
    int r = survey();
    if (r) {fail(-r); thread_terminate(current_thread()); return;}
    if (gFlags & WUJI_F_USB_AUDIT) {
        WUJI_LOG("wuji usb: survey only (wuji-f %#x)\n", gFlags);
        thread_terminate(current_thread());
        return;
    }
    wuji_usb_stats[0] = 2;
    wuji_usb_cdc_platform p;
    bzero(&p, sizeof p);
    if (!arena(p)) {fail(5); thread_terminate(current_thread()); return;}
    p.gcc_va = (uintptr_t)gGcc.va; p.usb_va = (uintptr_t)gDwc.va; p.smmu_va = (uintptr_t)gSmmu.va;
    next(kWhatTakeover, kDwc + 0xc704, 1200);
    const int up = wuji_usb_cdc_init(&p);
    status(up ? kStarted : kRefused);
    if (!up) {fail(6); thread_terminate(current_thread()); return;}
    wuji_usb_stats[0] = 3;
    WUJI_LOG("wuji usb: USB serial console up: VID 0x1209 PID 0x316d; on the Mac: cat /dev/cu.usbmodem*\n");
    serve();
    thread_terminate(current_thread());
}
}  // namespace

extern "C" void wuji_usb_start(void) {
    static bool started;
    uint32_t flags = 0;
    static const char arg[] __attribute__((section("__DATA_CONST,__const"))) = "wuji-f";
    if (started || !PE_parse_boot_argn(arg, &flags, sizeof flags) || !(flags & WUJI_F_USB)) return;
    started = true;
    gFlags = flags;
    WUJI_LOG("wuji usb: start (wuji-f %#x)\n", flags);
    thread_t thread = nullptr;
    if (kernel_thread_start(worker, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else WUJI_LOG("wuji usb: no thread\n");
}
