/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * wuji GPU performance and stability, boot argument wuji-f bit 0x10 (sub-bits in WujiGpuPerf.h). Nothing here touches a register:
 * the GPU's registers stay WujiGpu.c's (pandora_gpu_irq reads and clears RBBM_INT_0_STATUS), the GIC's ArmCpu's.
 *
 * 1. The GPU interrupt. WujiGpu.c already has pudding's patch 0216 path (pandora_gpu_irq, pandora_gpu_irq_attach, pandora_gpu_wait
 *    sleeping on the fence channel with a 2 ms fallback slice), but nothing on wuji ever attached the line, so every fence wait
 *    polled with delay(100) (apfs-100: "client 0 short fence polls timed out 31001 times", each poll a 100 us sleep/wake). The
 *    attach is the one UniXNU-myron (same SoC, Adreno 840, Gunyah) and UniXNU-sheng (SM8550) use:
 *      refs/myron-device/package/MyronGpuPower.cpp:1256  armcpu_spi_attach(332, false, gpuIrq, nullptr, &readback, &router)
 *      refs/UniXNU-sheng/package/GpuPowerProbe.cpp:718   gpuIrq: read RBBM_INT_0_STATUS, clear it before the EOI, storm guard
 *    with wuji's own retry for a GIC driver not started yet (package/WujiSoccp.cpp:376 attachIrqs). INTID 332 is wuji's DT
 *    qcom,kgsl-3d0@3d00000 interrupts <0 0x12c 4> ("kgsl_3d0_irq", SPI 300, level high). ArmCpu runs the handler in primary
 *    interrupt context on the boot CPU before the EOI (UniXNU drivers/ArmCpu/ArmCpu.cpp:350), so it must clear the level source:
 *    pandora_gpu_irq does (Linux a8xx_irq order). A storm (more than 20000 a second, or pudding's 64 empty in a row) masks the
 *    line and sends the waiters back to polling (pandora_gpu_irq_refuse).
 *
 * 2. DCVS (the silent-reset investigation). Every stable run so far had a constant GX level AND a constant DDR vote (fixed
 *    pandora_gpu_perf votes pandora_gpu_bw, default index 1, once at level 8), every DCVS run changed both together
 *    (gpu_opp_bw[]: 1,1,1,2,2,2,3,3,3 up to 500 MHz). The experiments separate the two (A: bandwidth frozen, B: GX frozen).
 *    The default mitigation is KGSL's ordering: KGSL's DCVS (kgsl_pwrctrl_pwrlevel_change -> gen8_gmu_dcvs_set) runs under the
 *    device mutex that its ringbuffer submissions take, so a GX/DDR transition never overlaps a WPTR write or a GX register access;
 *    myron's and sheng's governors (MyronGpuPower.cpp:1330, GpuPowerProbe.cpp:1874) vote from their own thread without it.
 *
 * 3. Statistics next to the "[PUGPU] SUBMIT" line: interrupts, waiter sleeps and misses, votes and their time.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <IOKit/IOReturn.h>
#include "WujiLog.h"
#include "WujiGpuPerf.h"

/* WujiGpu.c (pudding 0216, plus gpu-fixes.diff's refuse and stats). */
int pandora_gpu_irq(void);
void pandora_gpu_irq_attach(void (*enable)(void));
void pandora_gpu_irq_refuse(void);
void pandora_gpu_irq_stats(uint64_t out[6]);
/* UniXNU drivers/ArmCpu/ArmCpu.cpp, declared as package/WujiSoccp.cpp:48 declares it. */
extern int armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *) __attribute__((weak_import));
extern int armcpu_spi_mask(uint32_t, bool) __attribute__((weak_import));

#define WUJI_GPU_INTID       (32u + 0x12cu)   /* DT kgsl_3d0_irq <0 0x12c 4> */
#define WUJI_GPU_IRQ_STORM   20000u           /* interrupts in one second; a desktop at 120 Hz makes a few hundred */
#define WUJI_GPU_RATE_MS     250u

static const char kWujiF[] __attribute__((section("__DATA_CONST,__const"))) = "wuji-f";
static const char kGpuBw[] __attribute__((section("__DATA_CONST,__const"))) = "pandora_gpu_bw";

static uint32_t gpu_f;
static int gpu_f_read;

uint32_t
wuji_gpu_flags(void)
{
	if (!__atomic_load_n(&gpu_f_read, __ATOMIC_ACQUIRE)) {
		uint32_t v = 0;
		if (!PE_parse_boot_argn(kWujiF, &v, sizeof(v))) {
			v = 0;
		}
		gpu_f = (v & WUJI_F_GPU) ? v : 0;
		__atomic_store_n(&gpu_f_read, 1, __ATOMIC_RELEASE);
	}
	return gpu_f;
}

bool
wuji_gpu_fast_submit(void)
{
	const uint32_t f = wuji_gpu_flags();
	return f && !(f & WUJI_F_GPU_NO_FAST);
}

bool
wuji_gpu_vote_serial(void)
{
	const uint32_t f = wuji_gpu_flags();
	return f && !(f & WUJI_F_GPU_NO_SERIAL);
}

bool
wuji_gpu_dcvs_forced(void)
{
	return (wuji_gpu_flags() & WUJI_F_GPU_DCVS) != 0;
}

static uint32_t
gpu_experiment(void)
{
	return (wuji_gpu_flags() & WUJI_F_GPU_EXP_MASK) >> WUJI_F_GPU_EXP_SHIFT;   /* 0 none, 1 A, 2 B, 3 rate limit */
}

/* ---- the interrupt ---------------------------------------------------------------------------------------------------- */

static uint64_t irq_second_abs, irq_window_abs;
static uint32_t irq_in_window, irq_storms, irq_readback;
static uint64_t irq_router;
static int irq_attach_rc = -1;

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
		if (storm) {
			irq_storms++;
			pandora_gpu_irq_refuse();
		}
	}
}

/* gpu_irq_start (level 14, the GPU thread, GX on and the stale status cleared): attach the line, or refuse. */
static void
wuji_gpu_irq_enable(void)
{
	int rc = -1;
	if (armcpu_spi_attach) {
		/* WujiSoccp.cpp attachIrqs: the GIC driver may not have started yet. Unlike there (a thread of its own, 240 tries), this
		 * runs inside the GPU bring-up (gpu_level14, before the self-test and DCVS), so at most 5 s; the GIC has been up long
		 * before level 14 in every log (apfs-99: soccp attached at 36.121 s, level 14 at 36.218 s). */
		for (unsigned tries = 0;; ++tries) {
			rc = armcpu_spi_attach(WUJI_GPU_INTID, false, wuji_gpu_irq, NULL, &irq_readback, &irq_router);
			if (rc != (int)kIOReturnNotReady || tries == 20) {
				break;
			}
			IOSleep(250);
		}
	}
	irq_attach_rc = rc;
	if (rc != 0) {
		pandora_gpu_irq_refuse();
		WUJI_LOG("wuji gpu: interrupt %u not attached (%#x): fence waits keep polling\n", WUJI_GPU_INTID, (unsigned)rc);
		return;
	}
	WUJI_LOG("wuji gpu: interrupt %u attached (readback %#x, router %#llx)\n", WUJI_GPU_INTID, irq_readback,
	    (unsigned long long)irq_router);
}

void
wuji_gpu_perf_start(void)
{
	const uint32_t f = wuji_gpu_flags();
	if (!f) {
		return;
	}
	nanoseconds_to_absolutetime(NSEC_PER_SEC, &irq_second_abs);
	WUJI_LOG("wuji gpu: wuji-f %#x: interrupt %u, fast submit %u, serialized votes %u, forced dcvs %u, experiment %u\n", f,
	    !(f & WUJI_F_GPU_NO_IRQ), !(f & WUJI_F_GPU_NO_FAST), !(f & WUJI_F_GPU_NO_SERIAL), !!(f & WUJI_F_GPU_DCVS),
	    gpu_experiment());
	if (!(f & WUJI_F_GPU_NO_IRQ)) {
		pandora_gpu_irq_attach(wuji_gpu_irq_enable);   /* stored now; called by gpu_irq_start once level 14 is up */
	}
}

/* ---- DCVS ------------------------------------------------------------------------------------------------------------- */

static uint32_t dcvs_top_level, frozen_bw;
static uint64_t last_vote_abs, rate_abs;
static uint64_t votes, vote_us_sum, vote_us_max, votes_failed, votes_drained;
static uint32_t vote_lines, slow_lines;

void
wuji_gpu_dcvs_top(uint32_t top)
{
	if (!wuji_gpu_flags()) {
		return;
	}
	dcvs_top_level = top;
	frozen_bw = 1;   /* the fixed configuration's vote (WujiGpu.c level 8: pandora_gpu_bw, default 1) */
	(void)PE_parse_boot_argn(kGpuBw, &frozen_bw, sizeof(frozen_bw));
	nanoseconds_to_absolutetime((uint64_t)WUJI_GPU_RATE_MS * NSEC_PER_MSEC, &rate_abs);
	WUJI_LOG("wuji gpu: DCVS top level %u, experiment %u (1 bandwidth frozen at %u, 2 GX frozen at %u, 3 one vote per %u ms)\n",
	    top, gpu_experiment(), frozen_bw, top, WUJI_GPU_RATE_MS);
}

bool
wuji_gpu_dcvs_may_vote(uint64_t now_abs)
{
	if (gpu_experiment() != 3 || !last_vote_abs) {
		return true;
	}
	return now_abs - last_vote_abs >= rate_abs;
}

void
wuji_gpu_vote_filter(uint32_t *perf, uint32_t *bw)
{
	switch (gpu_experiment()) {
	case 1:
		*bw = frozen_bw ? frozen_bw : 1;
		break;
	case 2:
		if (dcvs_top_level) {
			*perf = dcvs_top_level;   /* the bandwidth stays the level DCVS asked for */
		}
		break;
	default:
		break;
	}
}

void
wuji_gpu_vote_done(uint32_t want, uint32_t perf, uint32_t bw, bool ok, uint64_t t0_abs, uint32_t drained, uint32_t pending,
    uint32_t pwr_clk_status)
{
	const uint32_t f = wuji_gpu_flags();
	if (!f) {
		return;
	}
	const uint64_t now = mach_absolute_time();
	uint64_t ns = 0;
	absolutetime_to_nanoseconds(now - t0_abs, &ns);
	const uint64_t us = ns / 1000;
	last_vote_abs = now;
	votes++;
	vote_us_sum += us;
	vote_us_max = MAX(vote_us_max, us);
	votes_failed += ok ? 0 : 1;
	votes_drained += drained ? 1 : 0;
	const bool verbose = (f & WUJI_F_GPU_VOTE_LOG) && vote_lines < 4000u;
	const bool slow = (!ok || us >= 5000) && slow_lines < 64u;
	if (verbose || slow) {
		if (verbose) {
			vote_lines++;
		} else {
			slow_lines++;
		}
		WUJI_LOG("wuji gpu: vote %llu: level %u (asked %u) bw %u acked %u in %llu us, drained %u x 100 us, %u pending, gx pwr %08x\n",
		    (unsigned long long)votes, perf, want, bw, ok, (unsigned long long)us, drained, pending, pwr_clk_status);
	}
}

/* Every 500 submissions (pandora_gpu_submit, under gpu_lock); a line every 5000. */
void
wuji_gpu_perf_report(uint64_t submits)
{
	if (!wuji_gpu_flags() || (submits != 500 && submits % 5000 != 0)) {
		return;
	}
	uint64_t s[6] = {0};
	pandora_gpu_irq_stats(s);
	/* Every submission ends with a fence that raises the line (CP_CACHE_FLUSH_TS, gpu_submit), so 500 of them with no interrupt
	 * while waiters slept and found their fence done only at the 2 ms slice means the line never fires (not forwarded by the
	 * hypervisor, or RBBM_INT_0_MASK not programmed below pudding_gpu=15): the waiters go back to polling every 100 us instead
	 * of every 2 ms. No register access: ArmCpu's mask and WujiGpu.c's refuse only. */
	if (submits == 500 && irq_attach_rc == 0 && s[0] == 0 && s[4] != 0) {
		if (armcpu_spi_mask) {
			(void)armcpu_spi_mask(WUJI_GPU_INTID, true);
		}
		pandora_gpu_irq_refuse();
		WUJI_LOG("wuji gpu: interrupt %u attached but silent for 500 submits (%llu waits missed): fence waits poll again\n",
		    WUJI_GPU_INTID, (unsigned long long)s[4]);
		s[5] = (s[5] & ~0xffffffffull) | 3u;
	}
	WUJI_LOG("wuji gpu: %llu submits; irq %d: %llu (fences %llu, empty %llu, storms %u, state %u, other %#x); waits slept %llu, "
	    "missed %llu; votes %llu (failed %llu, drained %llu, avg %llu us, max %llu us)\n", (unsigned long long)submits,
	    irq_attach_rc, (unsigned long long)s[0], (unsigned long long)s[1], (unsigned long long)s[2], irq_storms,
	    (unsigned)(s[5] & 0xffffffffu), (unsigned)(s[5] >> 32), (unsigned long long)s[3], (unsigned long long)s[4],
	    (unsigned long long)votes, (unsigned long long)votes_failed, (unsigned long long)votes_drained,
	    (unsigned long long)(votes ? vote_us_sum / votes : 0), (unsigned long long)vote_us_max);
}
