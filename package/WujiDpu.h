// SPDX-License-Identifier: BSD-2-Clause-Patent
// display120 for wuji (Lenovo TB324ZC, SM8850 DPU v13.0): the display pipes fetch the compositor's surfaces themselves (zero copy), flipped
// at the panel's own frame (tear effect, autorefresh), instead of a GPU copy of every frame into the boot loader's panel memory.
//
// Gate: boot-arg wuji-f (shared uint32 bitmask), bit WUJI_F_DISPLAY120. Clear: nothing here runs, nothing is mapped, every entry returns
// "not taken". Sub-options (only with WUJI_F_DISPLAY120 set):
//   WUJI_F_DISPLAY120             0x00000008  read-only survey: CTL / SSPP (REC0+REC1) / LM / INTF1 tear check + autorefresh / DSC /
//                                             apps SMMU route of SID 0x800, and the panel's tear-effect rate (<= 120 tear line reads 1 ms apart)
//   WUJI_F_DPU_SCANOUT            0x00080000  zero-copy scanout (requires early-retire=0): the display's own apps SMMU bank gets 4K stage-1 tables (panel memory
//                                             one to one + 32 MiB surface slots at 0x80000000), frames are flipped on the pipes
//   WUJI_F_DPU_NOFENCE            0x00100000  unsafe legacy diagnostic, now rejected at scanout init
//   WUJI_F_DPU_PANEL120           0x00200000  120 Hz content: INTF1 autorefresh frame count 2 -> 1 (a transfer at every tear effect; the
//                                             panel's TE is already ~120 Hz), TE gated as Linux dpu_hw_intf_disable_autorefresh, the
//                                             INTF1 frame counter counted before and after, the old value put back without a gain
//
// Reused code (cited at each place): UniXNU-pudding scripts/pudding_dpu.c (SM8850 DPU probe and scanout), UniXNU-data-a-live
// wsl/pandora_dpu.c (command mode with autorefresh, tear block, interrupt layout), mainline Linux dpu1 dpu_hw_intf.c (autorefresh).
#ifndef WUJI_DPU_H
#define WUJI_DPU_H
#include <stdint.h>
#include <stdbool.h>

#define WUJI_F_DISPLAY120   0x00000008u
#define WUJI_F_DPU_SCANOUT  0x00080000u
#define WUJI_F_DPU_NOFENCE  0x00100000u
#define WUJI_F_DPU_PANEL120 0x00200000u

#ifdef __cplusplus
extern "C" {
#endif
// The wuji-f word, or 0 when WUJI_F_DISPLAY120 is clear (so every sub-option reads as off too).
uint32_t wuji_dpu_flags(void);
// Read-only survey of what the boot loader left running (pudding_dpu_probe + pandora's tear/autorefresh rows). fb: the boot framebuffer.
void wuji_dpu_probe(uint64_t fb);
// Takes the display's SMMU bank and checks the pipes still fetch with zero faults. 0, or an errno: the GPU copy stays.
int wuji_dpu_scanout_init(uint64_t fb_pa, uint64_t fb_bytes, uint32_t w, uint32_t h);
// Surface pages (4 KiB physical pages) into a free 32 MiB slot: the slot's IOVA, 0 when none is free or a page cannot be mapped.
uint32_t wuji_dpu_map(const uint64_t *pages, uint32_t npages);
void wuji_dpu_unmap(uint32_t iova, uint32_t npages);
// Point every discovered pipe at iova (+ its horizontal offset) with stride, then CTL flush (and CTL start without autorefresh).
bool wuji_dpu_show(uint32_t iova, uint32_t stride);
// Back to the boot loader's panel memory (console, blank frames, frames the pipes cannot fetch).
bool wuji_dpu_panel(void);
// Until the pipes have latched iova (0: panel memory): CTL flush clear and CURRENT0 equal. Rolls back to the panel on an SMMU fault.
bool wuji_dpu_wait(uint32_t iova, uint32_t limit_ms);
bool wuji_dpu_ready(void);
bool wuji_dpu_on_panel(void);
// Measured transfer rate (Hz: tear line restarts, one per autorefresh transfer), 0 before the survey or when none was seen.
uint32_t wuji_dpu_te_hz(void);
uint32_t wuji_dpu_transfers(void);
void wuji_dpu_command_init(void);
// [0] flips, [1] latches, [2] latch total us, [3] latch max us, [4] wait timeouts, [5] SMMU faults, [6] maps, [7] map failures.
// [8] waits using a predicted wakeup, [9] total hardware polls.
void wuji_dpu_counts(uint64_t out[10]);

// WujiDpuPresent.cpp, called from LegacyDisplayProbe.cpp (see feat-display120.md for the exact edits).
void wuji_dpu_start(void);            // late probe, after wuji_battery_start(): survey (4 s later) + scanout init on a thread of its own
void wuji_dpu_note_prepare(void);     // top of native_legacy_prepare_scanout(): a frame is about to be drawn
#ifdef __cplusplus
}
class IOService;
class IOMemoryDescriptor;
// Top of native_legacy_gpu_offer(): true when the frame was taken (the display driver then waits for native_legacy_gpu_complete).
extern "C" bool wuji_dpu_offer(IOService *presenter, void *display, IOMemoryDescriptor *memory, uint64_t stride, uint32_t width,
                               uint32_t height, uint32_t format);
#endif
#endif
