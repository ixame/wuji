/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * wuji GPU interrupt (SPI 300 = INTID 332, DT kgsl_3d0_irq <0 0x12c 4>, level high), attached through ArmCpu's armcpu_spi_attach as
 * UniXNU-sheng (GpuPowerProbe.cpp irqAndTimer/gpuIrq) and UniXNU-myron (MyronGpuPower.cpp, same SoC) attach it. On by default; the
 * boot argument pandora_gpu_irq=0 (WujiGpu.c gpu_irq_start, pudding 0216) keeps the fence waits polling as before.
 *
 * Only the interrupt lives here. The DCVS investigation (the former wuji-f 0x10 sub-bits: serialized votes, experiments A/B, the
 * submission fast path) is not in the tree; it is kept as a separate patch and stays off (scratchpad realign-gpu.md).
 */
#ifndef WUJI_GPU_PERF_H
#define WUJI_GPU_PERF_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif
/* pandora_gpu_init, before the GPU thread starts: hands the interrupt's attach to pandora_gpu_irq_attach; gpu_irq_start calls it
 * once level 14 has the GPU up (RBBM_INT_0_MASK programmed by hw_init, level 15). */
void wuji_gpu_irq_init(void);
/* pandora_gpu_submit, with the 500-submission "[PUGPU] SUBMIT" line (under gpu_lock): the interrupt statistics, and at 500 a line
 * that never fired goes back to polling. */
void wuji_gpu_irq_report(uint64_t submits);
#ifdef __cplusplus
}
#endif
#endif
