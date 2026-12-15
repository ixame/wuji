/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * wuji GPU interrupt (WujiGpuPerf.h). Nothing here touches a GPU register: they stay WujiGpu.c's (pandora_gpu_irq reads and clears
 * RBBM_INT_0_STATUS), the GIC's ArmCpu's.
 *
 * WujiGpu.c has pudding's patch 0216 path (pandora_gpu_irq, pandora_gpu_irq_attach, pandora_gpu_wait sleeping on the fence channel
 * with a 2 ms fallback slice), but nothing on wuji attached the line, so every fence wait polled (apfs-100: "client 0 short fence
 * polls timed out 31001 times"). The official completion model is the GPU interrupt (Adreno740 NativeAdrenoIrq; docs gpu.md), and
 * the attach is the one the official boards use:
 *   refs/UniXNU-sheng/package/GpuPowerProbe.cpp irqAndTimer  armcpu_spi_attach(332, false, gpuIrq, nullptr, &readback, &router)
 *   refs/myron-device/package/MyronGpuPower.cpp (SM8850, A840)  the same call, after the A8XX interrupt mask is programmed
 *   gpuIrq (both): read RBBM_INT_0_STATUS and clear it before the EOI, a storm guard, then wake the waiters.
 * INTID 332 is wuji's DT qcom,kgsl-3d0@3d00000 interrupts <0 0x12c 4> (porting.toml gpu inputs: SPI 300, level high). ArmCpu runs
 * the handler in primary interrupt context on the boot CPU before the EOI (UniXNU drivers/ArmCpu/ArmCpu.cpp), so the level source
 * must be cleared there: pandora_gpu_irq does (Linux a8xx_irq order). A storm (more than 20000 a second, or pudding's 64 empty in a
 * row) masks the line and sends the waiters back to polling (pandora_gpu_irq_refuse). So does a line that never fires: 500
 * submissions, each ending with a CP_CACHE_FLUSH_TS fence that raises it, with no interrupt but waits that slept and found their
 * fence done only at the 2 ms slice (not forwarded by the hypervisor, or RBBM_INT_0_MASK not programmed below pudding_gpu=15).
 *
 * Off with pandora_gpu_irq=0 (WujiGpu.c gpu_irq_start). DCVS is not touched here: pandora_gpu_perf stays the GPU's level.
 */
#include <stdbool.h>
#include <sys/param.h>
#include <sys/systm.h>
#include <kern/clock.h>
#include <IOKit/IOReturn.h>
#include "WujiLog.h"
#include "WujiGpuPerf.h"

/* WujiGpu.c (pudding 0216, plus wuji's refuse and stats). */
int pandora_gpu_irq(void);
void pandora_gpu_irq_attach(void (*enable)(void));
void pandora_gpu_irq_refuse(void);
void pandora_gpu_irq_stats(uint64_t out[6]);
/* UniXNU drivers/ArmCpu/ArmCpu.cpp, declared as package/WujiSoccp.cpp declares it. */
extern int armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *) __attribute__((weak_import));
extern int armcpu_spi_mask(uint32_t, bool) __attribute__((weak_import));

#define WUJI_GPU_SPI         0x12cu                  /* DT kgsl_3d0_irq <0 0x12c 4> */
#define WUJI_GPU_INTID       (32u + WUJI_GPU_SPI)    /* 332 */
#define WUJI_GPU_IRQ_STORM   20000u                  /* interrupts in one second; a desktop at 120 Hz makes a few hundred */

static uint64_t irq_second_abs, irq_window_abs, irq_router;
static uint32_t irq_in_window, irq_storms, irq_readback, irq_rc;
static bool irq_attached;

/* Primary interrupt context, boot CPU, before the EOI (sheng's gpuIrq order: clear first, then wake). */
static void
wuji_gpu_irq(void *context)
{
	(void)context;
	const int off = pandora_gpu_irq();   /* RBBM_INT_0_STATUS read and cleared, fence waiters woken; 1 after 64 empty in a row */
	const uint64_t now = mach_absolute_time();
	if (now - irq_window_abs >= irq_second_abs) {
		irq_window_abs = now;
		irq_in_window = 0;
	}
	const bool storm = ++irq_in_window > WUJI_GPU_IRQ_STORM;
	if (off || storm) {
		if (armcpu_spi_mask) {
			(void)armcpu_spi_mask(WUJI_GPU_INTID, true);
		}
		irq_storms += storm;
		pandora_gpu_irq_refuse();   /* also after pandora_gpu_irq's own 64-empty stop: state 3 then off, never left on */
	}
}

/* gpu_irq_start (level 14 on the GPU thread, no lock held, GX on, the stale status cleared): attach the line, or refuse. */
static void
wuji_gpu_irq_enable(void)
{
	int rc = -1;
	if (armcpu_spi_attach) {
		WUJI_LOG("wuji gpu: next: first access, GIC SPI %u (INTID %u) for the GPU interrupt\n", WUJI_GPU_SPI, WUJI_GPU_INTID);
		IOSleep(1200);
		/* WujiSoccp.cpp attachIrqs: the GIC driver may not have started yet. Bounded: at most 20 more tries 250 ms apart; the GIC
		 * has been up long before level 14 in every log (apfs-99: soccp attached at 36.121 s, level 14 at 36.218 s). */
		for (unsigned tries = 0;; ++tries) {
			rc = armcpu_spi_attach(WUJI_GPU_INTID, false, wuji_gpu_irq, NULL, &irq_readback, &irq_router);
			if (rc != (int)kIOReturnNotReady || tries == 20) {
				break;
			}
			IOSleep(250);
		}
	}
	irq_rc = (uint32_t)rc;
	if (rc != 0) {
		pandora_gpu_irq_refuse();
		WUJI_LOG("wuji gpu: interrupt %u not attached (%#x): fence waits keep polling\n", WUJI_GPU_INTID, (unsigned)rc);
		return;
	}
	irq_attached = true;
	WUJI_LOG("wuji gpu: interrupt %u attached (readback %#x, router %#llx)\n", WUJI_GPU_INTID, irq_readback,
	    (unsigned long long)irq_router);
}

void
wuji_gpu_irq_init(void)
{
	nanoseconds_to_absolutetime(NSEC_PER_SEC, &irq_second_abs);
	pandora_gpu_irq_attach(wuji_gpu_irq_enable);   /* stored now; called by gpu_irq_start once level 14 is up */
}

/* Every 500 submissions (pandora_gpu_submit, under gpu_lock); a line at 500 and every 5000. */
void
wuji_gpu_irq_report(uint64_t submits)
{
	if (submits != 500 && submits % 5000 != 0) {
		return;
	}
	uint64_t s[6] = {0};
	pandora_gpu_irq_stats(s);
	/* Every submission ends with a fence that raises the line (CP_CACHE_FLUSH_TS, gpu_submit): 500 of them with no interrupt while
	 * waiters slept and found their fence done only at the 2 ms slice means the line never fires. Back to polling (64..256 us)
	 * instead of 2 ms slices. No register access: ArmCpu's mask and WujiGpu.c's refuse only. */
	if (submits == 500 && irq_attached && s[0] == 0 && s[4] != 0) {
		if (armcpu_spi_mask) {
			(void)armcpu_spi_mask(WUJI_GPU_INTID, true);
		}
		pandora_gpu_irq_refuse();
		WUJI_LOG("wuji gpu: interrupt %u attached but silent for 500 submits (%llu waits missed): fence waits poll again\n",
		    WUJI_GPU_INTID, (unsigned long long)s[4]);
		s[5] = (s[5] & ~0xffffffffull) | 3u;
	}
	WUJI_LOG("wuji gpu: %llu submits; irq attached %u (%#x): %llu (fences %llu, empty %llu, storms %u, state %u, other %#x); waits slept "
	    "%llu, missed %llu\n", (unsigned long long)submits, irq_attached, irq_rc,
	    (unsigned long long)s[0], (unsigned long long)s[1],
	    (unsigned long long)s[2], irq_storms, (unsigned)(s[5] & 0xffffffffu), (unsigned)(s[5] >> 32), (unsigned long long)s[3],
	    (unsigned long long)s[4]);
}
