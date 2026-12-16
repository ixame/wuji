// SPDX-License-Identifier: BSD-2-Clause-Patent
// display120 presenter for wuji: frames the display driver offers for the GPU copy (native_legacy_gpu_offer, LegacyDisplayProbe.cpp) are
// fetched by the display pipes themselves (WujiDpu.c) when wuji-f has WUJI_F_DISPLAY120 | WUJI_F_DPU_SCANOUT and the scanout came up.
//
// Per frame, on a thread of its own (the display work loop is never held by a fence or a latch):
//   1. the surface's pages into a 32 MiB slot of the display's SMMU bank, once per surface (kept like NativeGOPPresenter's Kept mappings and
//      NativeLegacyDisplay.cpp directSlot: the compositor swaps the same few surfaces);
//   2. the GPU fence issued when the swap was offered (pudding milestone 7, data-a-live 0192: pandora_gpu_wait(pandora_gpu_issued()) before
//      the flip; without it the pipes scan the top of a frame the GPU has not finished: "top of screen flickers while moving");
//   3. flip (SRC0_ADDR + stride on every rectangle, CTL flush) and wait for the latch at the next tear effect;
//   4. native_legacy_gpu_complete(display, 0), as the GPU client's completeSwap does (NativeGOPPresenter.cpp completeSwap).
// Anything the pipes cannot take (half float, a failed map, scanout off after a fault) goes back to the panel memory first and then to the
// GPU hand-off presenter, unchanged. A frame drawn into the panel memory without an offer (blank frames, the CPU copy) is noticed through
// native_legacy_prepare_scanout: when no offer follows within 4 ms, the pipes go back to the panel memory.
//
// Nothing runs and nothing is allocated unless wuji-f has the bits (WujiDpu.h).
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOReturn.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <machine/machine_routines.h>
#include "WujiLog.h"
#include "WujiDpu.h"
#include "WujiFrameStats.h"

extern "C" {
bool native_gop_gpu_offer(IOService *, void *display, IOMemoryDescriptor *, uint64_t stride, uint32_t width, uint32_t height, uint32_t format);
void native_legacy_gpu_complete(void *display, int status);
uint32_t pandora_gpu_issued(void);                          // WujiGpu.c: the last fence issued to the ring, 0 before the GPU is up
int pandora_gpu_wait(uint64_t fence, uint64_t timeout_ns);  // WujiGpu.c: 0, ETIMEDOUT, EINVAL
}

namespace {
constexpr uint32_t kBgrx8888 = 1;            // NativeGOPWire.h NGP_BGRX8888
constexpr unsigned kSlots = 6;               // <= WujiDpu.c SC_SLOTS (8)
constexpr unsigned kMaxPages = 8192;         // one 32 MiB slot of 4 KiB pages
constexpr uint64_t kFenceNs = 50000000ull;   // pudding: pandora_gpu_wait(issued, 50 ms)
constexpr uint32_t kLatchMs = 50;
constexpr uint64_t kPrepareNs = 4000000ull;  // prepare is only on the CPU paths (NativeLegacyDisplay.cpp:1562/1597/1682/1701), never before an offer
constexpr unsigned kSurveyDelayMs = 4000;    // startThread: the survey after the late probe's other starts

struct Frame {
    void *display;
    IOService *presenter;
    IOMemoryDescriptor *memory;   // retained by the offer, released when the frame is done
    uint64_t stride;
    uint32_t width, height, format, fence, transfer;
};
struct Slot {
    IOMemoryDescriptor *memory;   // retained and prepared while mapped
    uint64_t length, used;
    uint32_t iova, npages;
};
// [0] offers taken, [1] flipped and latched, [2] to the presenter, [3] failed, [4] fence waits, [5] fence wait total us, [6] longest us,
// [7] fence timeouts, [8] surfaces mapped, [9] surfaces let go, [10] back to the panel after a prepare without an offer.
struct State {
    IOLock *lock;
    bool on, pending;
    Frame frame;
    uint64_t prepareSeq, offeredSeq, restoredSeq, prepareAt;
    uint64_t *pages;
    Slot slots[kSlots];
    int shown, previous;          // on screen, and the one before it (still scanned when a latch timed out)
    uint32_t panelW, panelH;   // the boot framebuffer's size: the pipes' source rectangles fetch exactly this
    uint64_t clock;
    uint64_t stats[11];
};
WujiFrameStats frames;
State g;   // zero-filled (__bss): the native __DATA has no room for initialized state

void release(Slot &s) {
    if (!s.memory) return;
    wuji_dpu_unmap(s.iova, s.npages);
    s.memory->complete();
    s.memory->release();
    s = {};
    g.stats[9]++;
}

// The slot holding this surface, mapping it into the least recently used one that is not on screen (NativeLegacyDisplay.cpp directSlot).
int slotFor(IOMemoryDescriptor *memory) {
    const uint64_t length = memory->getLength();
    ++g.clock;
    for (unsigned k = 0; k < kSlots; ++k) {
        if (g.slots[k].memory == memory && g.slots[k].length == length) {g.slots[k].used = g.clock; return (int)k;}
    }
    int pick = -1;
    for (unsigned k = 0; k < kSlots; ++k) {
        if ((int)k == g.shown || (int)k == g.previous) continue;
        if (pick < 0 || !g.slots[k].memory || (g.slots[pick].memory && g.slots[k].used < g.slots[pick].used)) pick = (int)k;
    }
    if (pick < 0 || length > (uint64_t)kMaxPages * 4096u || length < 4096u) return -1;
    release(g.slots[pick]);
    if (memory->prepare() != kIOReturnSuccess) return -1;
    uint32_t count = 0;
    bool ok = true;
    for (IOByteCount offset = 0; offset < length && ok;) {
        IOByteCount seg = 0;
        const addr64_t pa = memory->getPhysicalSegment(offset, &seg, kIOMemoryMapperNone);
        if (!pa || (pa & 0xfff) || !seg) {ok = false; break;}
        for (IOByteCount at = 0; at < seg && offset + at < length; at += 4096) {
            if (count >= kMaxPages) {ok = false; break;}
            g.pages[count++] = pa + at;
        }
        offset += seg;
    }
    const uint32_t iova = ok ? wuji_dpu_map(g.pages, count) : 0;
    if (!iova) {memory->complete(); return -1;}
    memory->retain();
    g.slots[pick] = {memory, length, g.clock, iova, count};
    g.stats[8]++;
    if (g.stats[8] <= 8) WUJI_LOG("wuji dpu: surface %u: %llu bytes, %u pages at iova %#x\n", (unsigned)g.stats[8],
                                  (unsigned long long)length, count, iova);
    return pick;
}

void toPanel() {
    if (wuji_dpu_on_panel()) return;
    // A flush still pending (25 ms): the pipes keep reading the shown surface, so it stays shown (and mapped).
    if (!wuji_dpu_panel()) return;
    const bool latched = wuji_dpu_wait(0, kLatchMs);
    g.previous = latched ? -1 : g.shown;
    g.shown = -1;
}

// The scanout turned itself off (fault, first flip not latched): the pipes are back on the panel memory and no surface is fetched
// again, so the wired surfaces go back too (wuji_dpu_unmap only frees the slot once the scanout is off).
void releaseAll() {
    for (unsigned k = 0; k < kSlots; ++k) release(g.slots[k]);
    g.previous = g.shown = -1;
}

// Not for the pipes: the panel memory again, then the GPU hand-off (it completes the swap itself), or a failure the display driver turns into
// one CPU-copied frame (NativeLegacyDisplay.cpp finishGpuSwap, gpuBypass for one kick).
void fallback(const Frame &f) {
    frames.resetInterval();
    if (g.stats[2] + g.stats[3] < 3)
        WUJI_LOG("wuji dpu: fallback format %u size %ux%u stride %llu ready %u\n",
                 f.format, f.width, f.height, f.stride, (unsigned)wuji_dpu_ready());
    toPanel();
    if (f.presenter && native_gop_gpu_offer(f.presenter, f.display, f.memory, f.stride, f.width, f.height, f.format)) {
        g.stats[2]++;
        return;
    }
    g.stats[3]++;
    native_legacy_gpu_complete(f.display, kIOReturnUnsupported);
}

void present(const Frame &f) {
    if (!wuji_dpu_ready() && g.stats[8] != g.stats[9]) releaseAll();
    // The pipes fetch the boot framebuffer's rectangles (panelW x panelH) with the new stride: a surface of another size, or one shorter
    // than stride x rows, would be read past its end (an SMMU fault, scanout off for good).
    const uint64_t rowBytes = (uint64_t)f.width * 4u;
    const bool fits = f.format == kBgrx8888 && f.width == g.panelW && f.height == g.panelH && f.stride >= rowBytes && f.stride < 0x10000u &&
                      (f.stride & 3u) == 0u && f.stride * (f.height - 1u) + rowBytes <= f.memory->getLength();
    const int slot = (fits && wuji_dpu_ready()) ? slotFor(f.memory) : -1;
    if (slot < 0) {fallback(f); return;}
    uint64_t fenceNs = 0;
    if (!f.fence) {fallback(f); return;}
    {
        const uint64_t t0 = mach_absolute_time();
        const int rc = pandora_gpu_wait(f.fence, kFenceNs);
        absolutetime_to_nanoseconds(mach_absolute_time() - t0, &fenceNs);
        g.stats[4]++;
        g.stats[5] += fenceNs / 1000;
        if (fenceNs / 1000 > g.stats[6]) g.stats[6] = fenceNs / 1000;
        if (rc) {
            ++g.stats[7];
            WUJI_LOG("wuji dpu: fence %u rc %d, skipping direct flip\n", f.fence, rc);
            fallback(f);
            return;
        }
    }
    const uint32_t iova = g.slots[slot].iova;
    if (!wuji_dpu_show(iova, (uint32_t)f.stride)) {fallback(f); return;}
    const uint32_t committed = wuji_dpu_transfers();
    // The scanout may turn itself off here (fault, first flip not latched): the panel memory is back on, the frame goes to the presenter.
    const bool latched = wuji_dpu_wait(iova, kLatchMs);
    if (!latched && !wuji_dpu_ready()) {releaseAll(); fallback(f); return;}
    // After a timeout the pipes may still read the previous surface: it stays mapped until a later flip latches.
    g.previous = latched ? -1 : g.shown;
    g.shown = slot;
    if (!latched) {
        frames.resetInterval();
        native_legacy_gpu_complete(f.display, 0);
        return;
    }
    ++g.stats[1];
    const uint32_t now = wuji_dpu_transfers();
    uint64_t ns;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    const bool report = frames.latch(ns, now, now - f.transfer, now - committed, fenceNs);
    native_legacy_gpu_complete(f.display, 0);
    if (report) {
        WUJI_LOG("wuji frames: direct %llu n %u us %llu fps10 %u p50 %u p95 %u p99 %u max %u repeat %u late %u idle %u unknown %u fallback %llu fence8 %u post %u long20 %u\n",
            g.stats[1], frames.n, frames.elapsedNs / 1000, frames.fps10(), frames.percentile(50),
            frames.percentile(95), frames.percentile(99), frames.percentile(100), frames.repeats,
            frames.late, frames.idle, frames.untracked, g.stats[2] + g.stats[3], frames.slowFence, frames.postCommitLate, frames.longFrames);
        frames.nextWindow();
    }
    if (g.stats[1] <= 3 || (g.stats[1] & 1023) == 0) {
        uint64_t c[10];
        wuji_dpu_counts(c);
        WUJI_LOG("wuji dpu: flips %llu (latched %llu, mean %llu us, max %llu us, timeouts %llu, faults %llu) presenter %llu failed %llu "
                 "fence %llu waits mean %llu us max %llu us timeouts %llu, surfaces %llu/%llu, panel %llu paced %llu polls %llu\n",
                 c[0], c[1], c[1] ? c[2] / c[1] : 0, c[3], c[4], c[5], g.stats[2], g.stats[3], g.stats[4],
                 g.stats[4] ? g.stats[5] / g.stats[4] : 0, g.stats[6], g.stats[7], g.stats[8], g.stats[9], g.stats[10], c[8], c[9]);
    }
}

void worker(void *, wait_result_t) {
    IOLockLock(g.lock);
    for (;;) {
        if (g.pending) {
            const Frame f = g.frame;
            g.pending = false;
            IOLockUnlock(g.lock);
            present(f);
            f.memory->release();
            IOLockLock(g.lock);
            continue;
        }
        if (g.prepareSeq != g.offeredSeq && g.prepareSeq != g.restoredSeq) {
            const uint64_t seq = g.prepareSeq;
            uint64_t due = 0;
            nanoseconds_to_absolutetime(kPrepareNs, &due);
            due += g.prepareAt;
            if (mach_absolute_time() >= due) {
                g.restoredSeq = seq;
                IOLockUnlock(g.lock);
                if (!wuji_dpu_on_panel()) {frames.resetInterval(); toPanel(); g.stats[10]++;}
                IOLockLock(g.lock);
                continue;
            }
            IOLockSleepDeadline(g.lock, &g.frame, due, THREAD_UNINT);
            continue;
        }
        IOLockSleep(g.lock, &g.frame, THREAD_UNINT);
    }
}

void startThread(void *, wait_result_t) {
    // Keep MDSS probing separate from initial GPU and USB bring-up.
    WUJI_LOG("wuji dpu: survey in %u ms\n", kSurveyDelayMs);
    IOSleep(kSurveyDelayMs);
    PE_Video video = {};
    const uint32_t flags = wuji_dpu_flags();
    if (!PE_current_console(&video) && video.v_baseAddr && video.v_depth == 32) {
        const uint64_t fb = video.v_baseAddr, bytes = (uint64_t)video.v_rowBytes * video.v_height;
        wuji_dpu_probe(fb);
        if (flags & WUJI_F_DPU_SCANOUT) {
            // Wait until the touch and Wi-Fi workers have assigned their SMMU banks.
            // INTF1 has already switched, independently of direct presentation.
            IOSleep(23000);
            g.shown = g.previous = -1;
            g.panelW = (uint32_t)video.v_width;
            g.panelH = (uint32_t)video.v_height;
            g.lock = IOLockAlloc();
            g.pages = static_cast<uint64_t *>(IOMallocZeroData(kMaxPages * sizeof(uint64_t)));
            thread_t thread = nullptr;
            if (g.lock && g.pages && !wuji_dpu_scanout_init(fb, bytes, (uint32_t)video.v_width, (uint32_t)video.v_height) &&
                kernel_thread_start(worker, nullptr, &thread) == KERN_SUCCESS) {
                thread_deallocate(thread);
                wuji_dpu_command_init();
                __atomic_store_n(&g.on, true, __ATOMIC_RELEASE);
                WUJI_LOG("wuji dpu: zero-copy scanout on (tear effect %u Hz)\n", wuji_dpu_te_hz());
            }
        }
    } else {
        WUJI_LOG("wuji dpu: no 32-bit boot framebuffer: nothing done\n");
    }
    thread_terminate(current_thread());
}
}  // namespace

extern "C" void wuji_dpu_start(void) {
    if (!(wuji_dpu_flags() & WUJI_F_DISPLAY120)) return;
    thread_t thread = nullptr;
    if (kernel_thread_start(startThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}

extern "C" void wuji_dpu_note_prepare(void) {
    if (!__atomic_load_n(&g.on, __ATOMIC_ACQUIRE) || ml_at_interrupt_context() || !ml_get_interrupts_enabled()) return;
    IOLockLock(g.lock);
    g.prepareSeq++;
    g.prepareAt = mach_absolute_time();
    IOLockWakeup(g.lock, &g.frame, true);
    IOLockUnlock(g.lock);
}

extern "C" bool wuji_dpu_offer(IOService *presenter, void *display, IOMemoryDescriptor *memory, uint64_t stride, uint32_t width,
                               uint32_t height, uint32_t format) {
    if (!__atomic_load_n(&g.on, __ATOMIC_ACQUIRE) || !display || !memory) return false;
    // A frame the pipes cannot take while they show the panel memory: the hand-off as before, nothing to restore.
    if ((format != kBgrx8888 || width != g.panelW || height != g.panelH || !wuji_dpu_ready()) && wuji_dpu_on_panel()) {
        IOLockLock(g.lock);
        g.offeredSeq = g.prepareSeq;
        IOLockUnlock(g.lock);
        return false;
    }
    IOLockLock(g.lock);
    // The display driver offers one frame at a time (transferred stays set until native_legacy_gpu_complete).
    const bool taken = !g.pending;
    if (taken) {
        memory->retain();
        g.frame = {display, presenter, memory, stride, width, height, format, pandora_gpu_issued(), wuji_dpu_transfers()};
        g.pending = true;
        g.offeredSeq = g.prepareSeq;
        g.stats[0]++;
        IOLockWakeup(g.lock, &g.frame, true);
    }
    IOLockUnlock(g.lock);
    return taken;
}
