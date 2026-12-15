/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * wuji GPU performance and stability (boot argument wuji-f bit 0x10; with the bit clear every hook below is a no-op or false and
 * WujiGpu.c behaves exactly as before). WujiGpuPerf.c holds the policy and the GPU interrupt's attach; the mechanism sits in
 * WujiGpu.c (scratchpad gpu-fixes.diff), at the places named by each hook.
 *
 * wuji-f bits (all need 0x10; the sub-bits were free in package/ when this was written, renumber here if the lead's map differs):
 *   0x00000010  on: GPU interrupt (SPI 300 = INTID 332) for fence waits, the submission fast path, DCVS votes serialized with the
 *               submissions behind an idle gate, slow or failed votes logged
 *   0x00400000  without the vote serialization and idle gate
 *   0x00800000  without the submission fast path
 *   0x08000000  without the interrupt (fence waits poll every 100 us, as before)
 *   0x10000000  DCVS also when pandora_gpu_perf=N is given, with N as the top level (pandora_gpu_perf_max still wins)
 *   0x20000000  DCVS experiment A: the DDR bandwidth vote frozen at pandora_gpu_bw (default 1), only the GX level moves
 *   0x40000000  DCVS experiment B: the GX level frozen at the top, only the DDR bandwidth vote follows DCVS
 *   0x60000000  (both) no experiment, but at most one DCVS vote per 250 ms
 *   0x80000000  log every DCVS vote (level, bandwidth, time, drain, GX power state; at most 4000 lines)
 */
#ifndef WUJI_GPU_PERF_H
#define WUJI_GPU_PERF_H
#include <stdbool.h>
#include <stdint.h>

#define WUJI_F_GPU            0x00000010u
#define WUJI_F_GPU_NO_SERIAL  0x00400000u
#define WUJI_F_GPU_NO_FAST    0x00800000u
#define WUJI_F_GPU_NO_IRQ     0x08000000u
#define WUJI_F_GPU_DCVS       0x10000000u
#define WUJI_F_GPU_EXP_MASK   0x60000000u
#define WUJI_F_GPU_EXP_SHIFT  29
#define WUJI_F_GPU_VOTE_LOG   0x80000000u

#ifdef __cplusplus
extern "C" {
#endif
/* wuji-f when bit 0x10 is set, else 0. */
uint32_t wuji_gpu_flags(void);
/* pandora_gpu_init, after the driver tables: hands the interrupt's enable to pandora_gpu_irq_attach (level 14 calls it). */
void wuji_gpu_perf_start(void);
/* pandora_gpu_submit / ring_kick: the live-slot lookups, the 16 KiB dirty-page flush, the partial ring clean. */
bool wuji_gpu_fast_submit(void);
/* gpu_vote: take gpu_lock and drain the ring before the HFI vote. */
bool wuji_gpu_vote_serial(void);
/* gpu_thread / gpu_dcvs_thread: start DCVS although pandora_gpu_perf is given. */
bool wuji_gpu_dcvs_forced(void);
/* gpu_dcvs_thread: the top level it settled on (experiment B holds GX there). */
void wuji_gpu_dcvs_top(uint32_t top);
/* gpu_dcvs_thread, before a vote: false while the 250 ms rate limit holds the level. */
bool wuji_gpu_dcvs_may_vote(uint64_t now_abs);
/* gpu_vote, before the HFI message: the experiments' GX level and bandwidth index. */
void wuji_gpu_vote_filter(uint32_t *perf, uint32_t *bw);
/* gpu_vote, after the HFI message. */
void wuji_gpu_vote_done(uint32_t want, uint32_t perf, uint32_t bw, bool ok, uint64_t t0_abs, uint32_t drained, uint32_t pending,
    uint32_t pwr_clk_status);
/* pandora_gpu_submit, with its 500-submission statistics line (under gpu_lock). */
void wuji_gpu_perf_report(uint64_t submits);
#ifdef __cplusplus
}
#endif
#endif
