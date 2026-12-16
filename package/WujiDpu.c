/*
 * SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * wuji (Lenovo TB324ZC, SM8850 / Kaanapali, DPU v13.0) display controller: survey and zero-copy hardware scanout (display120).
 *
 * Gate: boot-arg wuji-f bit 0x8 (WUJI_F_DISPLAY120, WujiDpu.h). With it clear nothing here maps or touches a register.
 *
 * Ported from UniXNU-pudding scripts/pudding_dpu.c (Xiaomi 17, the same SoC, DPU and apps SMMU: "pudding_dpu.c:<line>" below), itself
 * data-a-live patches 0215 + 0217, and from UniXNU-data-a-live wsl/pandora_dpu.c (SM8850 in command mode with autorefresh, panel memory at
 * 0xfc800000 like wuji's: "pandora_dpu.c:<line>"). Register names and offsets are mainline Linux dpu1's (catalog/dpu_13_0_kaanapali.h,
 * dpu_hw_sspp_v13.c, dpu_hw_ctl.c, dpu_hw_intf.c), as pandora_dpu.c:5-9 states.
 *
 * What wuji has (Android DT captures/wuji-gpu/wuji.dts):
 *   - mdss_mdp@9800000, qcom,sde-hw-version 0xd0000000; apps-smmu@15000000 with qcom,handoff-smrs <0x800 0x02>: the display stream;
 *   - panel qcom,mdss_dsi_wuji_rm693a0_tianma_dvt2_cmd: Tianma RM693A0 AMOLED, 1600x2560, DSI command mode with the TE pin,
 *     DSC 1.1 10 bpc (two 800x256 slices, topology 2 LM / 2 DSC / 1 INTF), timings 120 (timing@0, default), 165, 144 and 60 Hz,
 *     switched by DCS FE 00, 38, FE 00, 2F <07|00|05|06>;
 *   - the boot loader's panel memory: 0xfc800000, 0xfa0000 bytes (1600 x 2560 x 4), which the GPU hand-off copies every frame into
 *     today (console-wuji.txt: "[PUGPU-UC] scanout for the hand-off: pa fc800000 segment fa0000"). Nothing in the kernel kicks the
 *     DPU, yet every copy reaches the panel: the boot loader left INTF1's tear-check autorefresh on (as pandora_dpu.c:295 found on its
 *     command-mode panel), so the pipes re-read that memory at every tear effect - while the GPU writes it (tearing).
 *
 * Register safety: before the first access to a region its name and address are logged (TouchProbe.cpp next()), reads come before
 * writes, and the survey is read only. Outside the scanout path the one write is WUJI_F_DPU_PANEL120's INTF1 autorefresh frame count
 * (dpu_autorefresh_120: TE gated, measured before and after, put back without a gain).
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/errno.h>
#include <stdarg.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <machine/machine_routines.h>
#include <vm/pmap.h>
#include <vm/vm_kern.h>
#include <vm/vm_kern_xnu.h>     /* xnu-12377: kmem_alloc_contig and KMA_* (as WujiGpu.c:161) */
#include <arm/caches_internal.h>
#include "WujiLog.h"
#include "WujiDpu.h"
#include "ArmSmmu4K.h"
#include "ArmSmmu4KContext.h"
#include "ArmSmmu4KProgram.h"
#include "ArmSmmu4KMmio.h"

extern vm_offset_t ml_io_map_unmappable(vm_offset_t, vm_size_t, uint32_t);
extern void ml_io_unmap(vm_offset_t, vm_size_t);
extern ppnum_t pmap_find_phys(pmap_t pmap, addr64_t va);
extern void IOSleep(unsigned int milliseconds);

/* pudding_dpu.c:41 (ml_io_map_unmappable, not ml_io_map: pandora_dpu.c:35-38, the io_submap is small). */
#define dpu_map(pa, len)  ml_io_map_unmappable((vm_offset_t)(pa), (vm_size_t)(len), VM_WIMG_IO)

/* pudding_dpu.c:43-54 */
#define DPU_MDSS_PA       0x09800000u
#define DPU_MDSS_LEN      0x001c8800u
#define DPU_MDP           0x1000u
#define DPU_CTL(n)        (DPU_MDP + 0x1f000u + 0x1000u * (n))
#define DPU_LM(n)         (DPU_MDP + 0x103000u + 0x8000u * (n))
#define DPU_INTF(n)       (DPU_MDP + 0x18d000u + 0x1000u * (n))
#define DPU_TEARI(n)      (DPU_MDP + 0x18d800u + 0x1000u * (n))
#define DPU_REC0          0x1000u
#define DPU_REC1          0x3000u
#define DPU_SMMU_PA       0x15000000u
#define DPU_SID           0x800u

/* CTL (dpu_hw_ctl.c) */
#define CTL_FLUSH         0x18u
#define CTL_START         0x1cu
#define CTL_INTF_ACTIVE   0xf4u
#define CTL_FETCH_ACTIVE  0xfcu
#define CTL_ACTIVE_BIT    (1u << 17)     /* pudding_dpu.c:519 */
/* INTF (dpu_hw_intf.c; the tear check and autorefresh sit in INTF on v13, pandora_dpu.c:49 and 266-269, sheng DisplayTimingProbe.cpp:42) */
#define INTF_TIMING_EN    0x000u
#define INTF_FRAME_COUNT  0x0acu
#define INTF_LINE_COUNT   0x0b0u
#define INTF_TEAR_CHECK   0x284u
#define INTF_TEAR_SYNC    0x288u
#define INTF_TEAR_LINE    0x2b0u
#define INTF_AUTOREFRESH  0x2b4u
#define AUTOREFRESH_EN    (1u << 31)

/* pudding_dpu.c:56-77 (slots: 8 x 32 MiB instead of 16 x 16 MiB, a 1600 x 2560 surface may exceed 16 MiB with its stride padding) */
#define SC_SMMU_BYTES     0x100000u
#define SC_SMR_VALID      (1u << 31)
#define SC_FSR_FAULT      (0x1feu | (1u << 30) | (1u << 31))
#define SC_ACTLR          0x1u               /* DT qcom,actlr <0x800 0x02 0x01> (pudding_dpu.c:61) */
#define SC_TABLE_PAGES    256u
#define SC_SLOT_BASE      0x80000000u
#define SC_SLOT_BYTES     (32u << 20)
#define SC_SLOTS          8u
#define SC_MAX_PIPES      4u
#define SC_OP_MODE        0x08u
#define SC_SRC_SIZE       0x14u
#define SC_SRC_XY         0x18u
#define SC_OUT_SIZE       0x1cu
#define SC_OUT_XY         0x20u
#define SC_SRC0_ADDR      0x4cu
#define SC_SRC1_ADDR      0x50u              /* plane 1 (unused for one-plane RGB), printed by pandora_dpu.c:239; read only */
#define SC_YSTRIDE0       0x5cu
#define SC_CURRENT0       0x64u
#define SC_ACTIVE         0xc8u
#define SC_PIPE_FLUSH     0xd4u

/* pudding_dpu.c:79-94; names inline (no string literals: the native __TEXT is full) and the table in __DATA_CONST. */
struct dpu_sspp_desc {
	char name[5];
	uint8_t flush_bit;
	uint8_t fetch_bit;
	uint32_t base;
};
static const struct dpu_sspp_desc dpu_sspp[] __attribute__((section("__DATA_CONST,__const"))) = {
	{ "vig0",  0u, 16u, 0x2b000u },
	{ "vig1",  1u, 17u, 0x34000u },
	{ "vig2",  2u, 18u, 0x3d000u },
	{ "vig3", 18u, 19u, 0x46000u },
	{ "dma0", 11u,  0u, 0x97000u },
	{ "dma1", 12u,  1u, 0xa0000u },
	{ "dma2", 24u,  2u, 0xa9000u },
	{ "dma3", 25u,  3u, 0xb2000u },
	{ "dma4", 13u,  4u, 0xbb000u },
	{ "dma5", 14u,  5u, 0xc4000u },
};
#define DPU_NSSPP (sizeof(dpu_sspp) / sizeof(dpu_sspp[0]))

static vm_offset_t dpu_va;
static uint32_t dpu_te_hz;

uint32_t
wuji_dpu_flags(void)
{
	static const char arg[] __attribute__((section("__DATA_CONST,__const"))) = "wuji-f";
	uint32_t v = 0;
	if (!PE_parse_boot_argn(arg, &v, sizeof(v)) || !(v & WUJI_F_DISPLAY120)) {
		return 0;
	}
	return v;
}

/*
 * TouchProbe.cpp next(): a bus hang on first access leaves this as the last line. The console log reaches the disk about once a
 * second (apfs-103 hung with up to a second of lines lost, the survey's 50 ms pause among them), so the pause is longer than that.
 */
#define DPU_NEXT_MS 1200u
static void
dpu_next(const char *what, uint64_t pa)
{
	WUJI_LOG("wuji dpu: next: first access to %s at %#llx\n", what, (unsigned long long)pa);
	IOSleep(DPU_NEXT_MS);
}
/* A checkpoint whose name stays out of the native __TEXT (WujiLog.h). */
#define DPU_NEXT(literal, pa) do { \
	static const char dpu_next_what[] __attribute__((section("__DATA_CONST,__const"))) = literal; \
	dpu_next(dpu_next_what, (pa)); \
} while (0)

static inline uint32_t
dpu_rd(uint32_t off)
{
	return *(volatile uint32_t *)(dpu_va + off);
}

static inline void
dpu_wr(uint32_t off, uint32_t v)
{
	*(volatile uint32_t *)(dpu_va + off) = v;
}

static inline uint32_t
io_rd(vm_offset_t va, uint32_t off)
{
	return *(volatile uint32_t *)(va + off);
}

static bool
dpu_mapped(void)
{
	if (!dpu_va) {
		static const char what[] __attribute__((section("__DATA_CONST,__const"))) = "MDSS (DPU v13)";
		dpu_next(what, DPU_MDSS_PA);
		dpu_va = dpu_map(DPU_MDSS_PA, DPU_MDSS_LEN);
	}
	return dpu_va != 0;
}

/*
 * pudding_dpu.c:128-136, the page unmapped again (WujiGpu.c:131: ml_io_map_unmappable windows can be taken back). io_map maps whole
 * 16 KiB kernel pages and returns the 4 KiB page's offset inside it: the unmap takes the 16 KiB page from its start, as
 * vm_map_delete panics on a start that is not page aligned (vm_map.c __vm_map_delete_misaligned_panic) - which three tables in
 * four would have hit.
 */
static uint64_t
phys_rd64(uint64_t pa)
{
	vm_offset_t va = dpu_map(pa & ~0xfffull, 0x1000u);
	if (!va) {
		return 0;
	}
	const uint64_t v = *(volatile uint64_t *)(va + (pa & 0xff8u));
	ml_io_unmap(va & ~(vm_offset_t)PAGE_MASK, PAGE_SIZE);
	return v;
}

/* pudding_dpu.c:138-163 */
static uint64_t
dpu_walk(uint64_t ttbr, uint32_t tcr, uint64_t iova)
{
	const unsigned t0sz = tcr & 0x3fu, bits = 64u - t0sz;
	unsigned level = bits > 39u ? 0u : bits > 30u ? 1u : 2u;
	uint64_t table = ttbr & 0x0000fffffffff000ull;
	if (((tcr >> 14) & 3u) != 0u) {
		return ~0ull;
	}
	for (; level <= 3u; level++) {
		const unsigned shift = 12u + 9u * (3u - level);
		const uint64_t d = phys_rd64(table + 8u * ((iova >> shift) & 0x1ffu));
		if ((d & 1u) == 0u) {
			return ~0ull;
		}
		if (level < 3u && (d & 2u) == 0u) {
			return (d & 0x0000fffffffff000ull & ~((1ull << shift) - 1ull)) | (iova & ((1ull << shift) - 1ull));
		}
		if (level == 3u) {
			return (d & 0x0000fffffffff000ull) | (iova & 0xfffu);
		}
		table = d & 0x0000fffffffff000ull;
	}
	return ~0ull;
}

/* pudding_dpu.c:165-213 (one mapping of the SMMU window for all reads) */
static void
dpu_smmu_dump(uint64_t fetch, uint64_t fb)
{
	static const char what[] __attribute__((section("__DATA_CONST,__const"))) = "apps SMMU (read)";
	dpu_next(what, DPU_SMMU_PA);
	vm_offset_t smmu = dpu_map(DPU_SMMU_PA, SC_SMMU_BYTES);
	if (!smmu) {
		WUJI_LOG("wuji dpu: apps SMMU not mapped\n");
		return;
	}
	const uint32_t id0 = io_rd(smmu, 0x20u), id1 = io_rd(smmu, 0x24u), nsmr = id0 & 0xffu;
	const uint64_t page = (id1 & (1u << 31)) ? 0x10000ull : 0x1000ull;
	const uint64_t numpage = 1ull << (((id1 >> 28) & 7u) + 1u);
	bool any = false;
	for (unsigned i = 0; i < nsmr; i++) {
		const uint32_t smr = io_rd(smmu, 0x800u + 4u * i);
		if (!(smr & SC_SMR_VALID) || ((DPU_SID ^ smr) & ~(smr >> 16) & 0x7fffu) != 0u) {
			continue;
		}
		any = true;
		const uint32_t s2cr = io_rd(smmu, 0xc00u + 4u * i);
		const uint32_t type = (s2cr >> 16) & 3u, cb = s2cr & 0xffu;
		WUJI_LOG("wuji dpu: SMMU SMR %u %08x (id %#x mask %#x) S2CR %08x (type %u: 0 translate 1 bypass 2 fault, bank %u)\n",
		    i, smr, smr & 0x7fffu, (smr >> 16) & 0x7fffu, s2cr, type, cb);
		const uint64_t cb_off = numpage * page + cb * page;
		if (type != 0u || cb_off + 0x1000u > SC_SMMU_BYTES) {
			continue;
		}
		const uint32_t cbar = io_rd(smmu, (uint32_t)(page + 4u * cb)), cba2r = io_rd(smmu, (uint32_t)(page + 0x800u + 4u * cb));
		const uint32_t sctlr = io_rd(smmu, (uint32_t)cb_off), tcr = io_rd(smmu, (uint32_t)cb_off + 0x30u);
		const uint64_t ttbr0 = io_rd(smmu, (uint32_t)cb_off + 0x20u) | ((uint64_t)io_rd(smmu, (uint32_t)cb_off + 0x24u) << 32);
		WUJI_LOG("wuji dpu: SMMU bank %u: cbar %08x cba2r %08x sctlr %08x actlr %08x tcr %08x ttbr0 %#llx fsr %08x\n",
		    cb, cbar, cba2r, sctlr, io_rd(smmu, (uint32_t)cb_off + 4u), tcr, (unsigned long long)ttbr0,
		    io_rd(smmu, (uint32_t)cb_off + 0x58u));
		if ((sctlr & 1u) && fetch) {
			/* Memory the boot loader's tables sit in, read through a fresh device mapping: an address outside the VM stops here. */
			DPU_NEXT("SMMU page tables (walk)", ttbr0 & 0x0000fffffffff000ull);
			const uint64_t pa = dpu_walk(ttbr0, tcr, fetch);
			WUJI_LOG("wuji dpu: SMMU walk %#llx -> %#llx (fb %#llx)\n", (unsigned long long)fetch, (unsigned long long)pa,
			    (unsigned long long)fb);
		} else if (fetch) {
			WUJI_LOG("wuji dpu: SMMU bank %u translation off: the pipes fetch %#llx as it is\n", cb, (unsigned long long)fetch);
		}
	}
	if (!any) {
		WUJI_LOG("wuji dpu: no SMMU stream match for %#x (of %u)\n", DPU_SID, nsmr);
	}
	ml_io_unmap(smmu, SC_SMMU_BYTES);
}

/* pudding_dpu.c:215-233 / pandora_dpu.c:174-189 */
static void
dpu_sample(uint32_t when, uint32_t pipes)
{
	WUJI_LOG("wuji dpu: t+%ums: intf1 frame %u line %u tear-line %u st %08x intr %08x | ctl0 flush %08x ctl1 flush %08x\n",
	    when, dpu_rd(DPU_INTF(1) + INTF_FRAME_COUNT), dpu_rd(DPU_INTF(1) + INTF_LINE_COUNT), dpu_rd(DPU_INTF(1) + INTF_TEAR_LINE),
	    dpu_rd(DPU_INTF(1) + 0x26cu), dpu_rd(DPU_INTF(1) + 0x1c4u), dpu_rd(DPU_CTL(0) + CTL_FLUSH), dpu_rd(DPU_CTL(1) + CTL_FLUSH));
	for (unsigned p = 0; p < DPU_NSSPP; p++) {
		if (pipes & (1u << p)) {
			const uint32_t b = DPU_MDP + dpu_sspp[p].base;
			WUJI_LOG("wuji dpu: t+%ums: %s cur %08x/%08x act %08x fl %08x\n", when, dpu_sspp[p].name,
			    dpu_rd(b + DPU_REC0 + SC_CURRENT0), dpu_rd(b + DPU_REC1 + SC_CURRENT0), dpu_rd(b + DPU_REC0 + SC_ACTIVE),
			    dpu_rd(b + DPU_REC0 + SC_PIPE_FLUSH));
		}
	}
}

/*
 * The panel's tear-effect rate, read only, from INTF1's tear line counter (INTF_TEAR_LINE_COUNT 0x2b0, dpu_hw_intf.c): it counts lines
 * on the MDP vsync clock (19.2 MHz / vsync_count a second, vsync_count = INTF_TEAR_SYNC_CONFIG_VSYNC 0x288 bits 18:0, counter enable bit
 * 19) and restarts, so a restart is a value well below the last one. Linux reads it as the write pointer's line count
 * (dpu_hw_intf_get_vsync_info wr_ptr_line_count; the TE-synced read pointer is INT_COUNT_VAL, not read here), so a restart may mark
 * each transfer - with autorefresh 2 (apfs-106: 80000002) every second TE - rather than each TE: the rate printed after the measurement
 * comes with the autorefresh frame count to tell the two apart (dpu_autorefresh_120 counts INTF1's frame counter instead). It moves in
 * command mode; 0xac/0xb0 are the timing engine's frame and line counters, off here (apfs-106: eng 0, count-en 0xa8 0) and no longer
 * used for the rate. 0x2b0, 0x284 and 0x288 are registers pudding_dpu.c:220 and
 * pandora_dpu.c:178/267 read on SM8850 (pandora in command mode with autorefresh, as wuji); they sit on the MDP core and vsync clocks,
 * not on the DSI pixel clock.
 *
 * Bounded by count and by time, never by the counter: at most DPU_TE_SAMPLES reads, each after IOSleep(1) (the thread blocks; no lock,
 * interrupts on), and never past DPU_TE_MAX_NS. The old loop (100 ms of delay(20), some 5000 reads and as many 20 us timer waits) did
 * not hang apfs-106 - its checkpoint's 1.2 s pause lasted until 105.1 s and the tablet stopped after 104.893 s, as wuji_audio_start
 * ran - but it had no reason to read that often. Nothing is sampled when the tear check or its vsync counter is off.
 * 0 when not measured or under two restarts. The peak line count gives a second estimate (an upper bound: the true peak is up to one
 * sample's worth of lines higher), logged only.
 */
#define DPU_TE_SAMPLES  120u
#define DPU_TE_MAX_NS   200000000ull
#define DPU_VSYNC_HZ    19200000ull
static uint32_t
dpu_measure_te(void)
{
	const uint32_t check = dpu_rd(DPU_INTF(1) + INTF_TEAR_CHECK), sync = dpu_rd(DPU_INTF(1) + INTF_TEAR_SYNC);
	const uint32_t vcount = sync & 0x7ffffu;
	if (!(check & 1u) || !(sync & (1u << 19)) || vcount == 0u) {
		WUJI_LOG("wuji dpu: tear effect: tear check %08x sync %08x off: not measured\n", check, sync);
		return 0;
	}
	uint32_t last = dpu_rd(DPU_INTF(1) + INTF_TEAR_LINE) & 0xffffu, restarts = 0, moved = 0, peak = last, n = 0;
	const uint64_t t0 = mach_absolute_time();
	uint64_t ns = 0;
	while (n < DPU_TE_SAMPLES && ns < DPU_TE_MAX_NS) {
		IOSleep(1);
		const uint32_t now = dpu_rd(DPU_INTF(1) + INTF_TEAR_LINE) & 0xffffu;
		if (now != last) {
			moved++;
		}
		if (now + 16u < last) {
			restarts++;
		}
		if (now > peak) {
			peak = now;
		}
		last = now;
		n++;
		absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
	}
	const uint32_t hz = (restarts >= 2u && ns != 0u) ? (uint32_t)(((uint64_t)restarts * 1000000000ull + ns / 2u) / ns) : 0u;
	const uint32_t peak_hz = (uint32_t)(DPU_VSYNC_HZ / ((uint64_t)vcount * ((uint64_t)peak + 1u)));
	WUJI_LOG("wuji dpu: tear effect: %u restarts in %u samples, %llu us (%u changes): %u Hz; peak line %u, vsync count %u: at most %u Hz\n",
	    restarts, n, (unsigned long long)(ns / 1000u), moved, hz, peak, vcount, peak_hz);
	return hz;
}

/*
 * WUJI_F_DPU_PANEL120: one transfer per tear effect (INTF1 autorefresh frame count 1) instead of the boot loader's one per two.
 *
 * Why not the panel's DCS timing switch (FE 00, 38, FE 00, 2F 07, which this bit sent before): the panel already runs its 120 Hz timing
 * (DT timing@0, framerate 0x78, the first and default one). apfs-108..111: INTF1's frame counter (0xac, one count per transfer) went
 * 6121 -> 6129 in 136 ms, about 59 transfers/s, with autorefresh 80000002, so the tear effect is about 118 Hz; the tear line counter
 * moves for about 8 ms (2560 lines at the 320 kHz line clock, vsync count 60) out of each 16.7 ms. The 120 Hz lever is the frame count:
 * pandora (data-a-live PLAN.md:472, SM8850 in command mode as wuji) runs its boot loader's 80000001 at 12 frames in 100 ms.
 *
 * Changing it while enabled follows mainline Linux dpu1 dpu_hw_intf.c dpu_hw_intf_disable_autorefresh (the only autorefresh change the
 * kernel driver makes on a live command-mode interface): external TE off (connect_external_te(false): INTF_TEAR_SYNC_CONFIG_VSYNC 0x288
 * bit 20), autorefresh configuration (setup_autorefresh_config: bit 31 | frame count), poll until no frame is being written
 * (get_vsync_info wr_ptr_line_count, INTF_TEAR_LINE_COUNT 0x2b0: 0 or >= vdisplay; DPU_ENC_MAX_POLL_TIMEOUT_US 2000 steps, at most
 * KICKOFF_TIMEOUT_MS 84), TE back on. The written value is the new configuration rather than 0: autorefresh never stops, so no CTL
 * start is needed (fuxi 0087: a CTL start on top of autorefresh corrupts the DSC stream). vdisplay is the tear check's vsync init
 * value (0x294, Linux tearcheck vsync_init_val = vdisplay; 0xa00 = 2560 here). The same steps put the old value back.
 *
 * Verified, not assumed: INTF1's frame counter is counted over DPU_RATE_MS before and after. Kept only at 3/2 of the old rate or more
 * (a DSI link slower than 120 frames would leave the rate where it was); otherwise, or with no transfer at all, the old value is
 * written back the same way and the rate counted again. Nothing is written without INTF1 driven by a CTL, autorefresh on with a frame
 * count above 1, the tear check on, the external TE connected and a frame counter that counts.
 */
#define INTF_TEAR_INIT    0x294u
#define TEAR_EXT_TE       (1u << 20)
#define DPU_AR_POLL_US    2000u
#define DPU_AR_MAX_US     84000u
#define DPU_RATE_MS       500u

/* INTF1 transfers per second over DPU_RATE_MS (the frame counter, 32 bits: the difference survives a wrap). */
static uint32_t
dpu_transfer_rate(void)
{
	const uint32_t f0 = dpu_rd(DPU_INTF(1) + INTF_FRAME_COUNT);
	const uint64_t t0 = mach_absolute_time();
	IOSleep(DPU_RATE_MS);
	const uint32_t f1 = dpu_rd(DPU_INTF(1) + INTF_FRAME_COUNT);
	uint64_t ns = 0;
	absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
	return ns ? (uint32_t)(((uint64_t)(f1 - f0) * 1000000000ull + ns / 2u) / ns) : 0u;
}

/* dpu_hw_intf_disable_autorefresh's steps with cfg written in step 2. us: how long the poll took. false: a frame still in flight. */
static bool
dpu_autorefresh_set(uint32_t cfg, uint32_t vdisplay, uint32_t *us)
{
	const uint32_t i = DPU_INTF(1), sync = dpu_rd(i + INTF_TEAR_SYNC);
	dpu_wr(i + INTF_TEAR_SYNC, sync & ~TEAR_EXT_TE);
	__asm__ volatile ("dsb sy" ::: "memory");
	dpu_wr(i + INTF_AUTOREFRESH, cfg);
	__asm__ volatile ("dsb sy" ::: "memory");
	bool idle = false;
	uint32_t waited = 0;
	while (!idle && waited <= DPU_AR_MAX_US) {
		delay(DPU_AR_POLL_US);
		waited += DPU_AR_POLL_US;
		const uint32_t line = dpu_rd(i + INTF_TEAR_LINE) & 0xffffu;
		idle = line == 0u || line >= vdisplay;
	}
	dpu_wr(i + INTF_TEAR_SYNC, sync);
	__asm__ volatile ("dsb sy" ::: "memory");
	*us = waited;
	return idle;
}

static void
dpu_autorefresh_120(void)
{
	const uint32_t i = DPU_INTF(1);
	const uint32_t ar = dpu_rd(i + INTF_AUTOREFRESH), check = dpu_rd(i + INTF_TEAR_CHECK), sync = dpu_rd(i + INTF_TEAR_SYNC);
	const uint32_t vdisplay = dpu_rd(i + INTF_TEAR_INIT) & 0xffffu;
	if (!(ar & AUTOREFRESH_EN) || (ar & 0xffffu) <= 1u || !(check & 1u) || !(sync & TEAR_EXT_TE) || vdisplay == 0u) {
		WUJI_LOG("wuji dpu: 120 Hz: autorefresh %08x tear check %08x sync %08x vdisplay %u: not changed\n", ar, check, sync, vdisplay);
		return;
	}
	const uint32_t before = dpu_transfer_rate();
	WUJI_LOG("wuji dpu: 120 Hz: intf1 %u transfers/s with autorefresh %08x\n", before, ar);
	if (before == 0u) {   /* the frame counter does not count here: no way to verify a change, so none is made */
		return;
	}
	DPU_NEXT("DPU INTF1 autorefresh (write: frame count 1)", DPU_MDSS_PA + i + INTF_AUTOREFRESH);
	uint32_t us = 0;
	const bool idle = dpu_autorefresh_set(AUTOREFRESH_EN | 1u, vdisplay, &us);
	const uint32_t after = dpu_transfer_rate();
	WUJI_LOG("wuji dpu: 120 Hz: autorefresh %08x -> %08x (transfer done %u, %u us): intf1 %u -> %u transfers/s\n",
	    ar, dpu_rd(i + INTF_AUTOREFRESH), (unsigned)idle, us, before, after);
	if (!idle || after < 110u || after > 130u || 2u * after < 3u * before) {
		const bool idle2 = dpu_autorefresh_set(ar, vdisplay, &us);
		WUJI_LOG("wuji dpu: 120 Hz: no gain, autorefresh back to %08x (transfer done %u, %u us): intf1 %u transfers/s\n",
		    dpu_rd(i + INTF_AUTOREFRESH), (unsigned)idle2, us, dpu_transfer_rate());
	}
	dpu_te_hz = dpu_measure_te();
}

/* pudding_dpu.c:235-302, with pandora_dpu.c:255-269 (mixers, tear check and autorefresh) and the tear-effect rate. */
void
wuji_dpu_probe(uint64_t fb)
{
	static bool probed = false;
	if (probed || !(wuji_dpu_flags() & WUJI_F_DISPLAY120)) {
		return;
	}
	probed = true;
	if (!dpu_mapped()) {
		WUJI_LOG("wuji dpu: MDSS not mapped\n");
		return;
	}
	WUJI_LOG("wuji dpu: MDSS hw %08x DPU top %08x %08x %08x %08x\n",
	    dpu_rd(0u), dpu_rd(DPU_MDP), dpu_rd(DPU_MDP + 4u), dpu_rd(DPU_MDP + 8u), dpu_rd(DPU_MDP + 0xcu));
	/* Each group of blocks behind a checkpoint of its own: a hang names the group (apfs-103 left nothing). */
	DPU_NEXT("DPU CTL 0-5", DPU_MDSS_PA + DPU_CTL(0));
	uint32_t intf_used = 0;   /* the interfaces some CTL drives (CTL_INTF_ACTIVE bit n = INTF n, dpu_hw_ctl.c) */
	for (unsigned n = 0; n < 6u; n++) {
		const uint32_t c = DPU_CTL(n);
		const uint32_t intf = dpu_rd(c + CTL_INTF_ACTIVE), fetch = dpu_rd(c + CTL_FETCH_ACTIVE), pipe = dpu_rd(c + 0x12cu);
		intf_used |= intf;
		if (intf == 0u && fetch == 0u && pipe == 0u) {
			continue;
		}
		WUJI_LOG("wuji dpu: ctl%u: top %08x fl %08x start %08x intf %08x fetch %08x pipe %08x layer %08x merge3d %08x dsc %08x\n",
		    n, dpu_rd(c + 0x14u), dpu_rd(c + CTL_FLUSH), dpu_rd(c + CTL_START), intf, fetch, pipe, dpu_rd(c + 0x130u),
		    dpu_rd(c + 0xe4u), dpu_rd(c + 0xe8u));
	}
	uint32_t pipes = 0;
	uint64_t fetch = 0;
	DPU_NEXT("DPU SSPP vig0-3 dma0-5", DPU_MDSS_PA + DPU_MDP + dpu_sspp[0].base);
	for (unsigned p = 0; p < DPU_NSSPP; p++) {
		const uint32_t b = DPU_MDP + dpu_sspp[p].base;
		for (unsigned r = 0; r < 2u; r++) {
			const uint32_t q = b + (r ? DPU_REC1 : DPU_REC0);
			const uint32_t size = dpu_rd(q + SC_SRC_SIZE), addr = dpu_rd(q + SC_SRC0_ADDR), cur = dpu_rd(q + SC_CURRENT0);
			if (size == 0u && addr == 0u && cur == 0u) {
				continue;
			}
			pipes |= 1u << p;
			if (!fetch && (cur || addr)) {
				fetch = cur ? cur : addr;
			}
			WUJI_LOG("wuji dpu: %s r%u: fmt %08x unp %08x op %08x src %08x xy %08x out %08x oxy %08x addr %08x src1 %08x str %08x cur %08x\n",
			    dpu_sspp[p].name, r, dpu_rd(q + 0x0u), dpu_rd(q + 0x4u), dpu_rd(q + SC_OP_MODE), size, dpu_rd(q + SC_SRC_XY),
			    dpu_rd(q + SC_OUT_SIZE), dpu_rd(q + SC_OUT_XY), addr, dpu_rd(q + SC_SRC1_ADDR), dpu_rd(q + SC_YSTRIDE0), cur);
		}
	}
	DPU_NEXT("DPU LM 0-3", DPU_MDSS_PA + DPU_LM(0));
	for (unsigned n = 0; n < 4u; n++) {
		const uint32_t m = DPU_LM(n);
		WUJI_LOG("wuji dpu: lm%u: op %08x out %08x stage0 op %08x fg %08x stage1 op %08x fg %08x\n", n, dpu_rd(m + 0x0u),
		    dpu_rd(m + 0x4u), dpu_rd(m + 0x40u), dpu_rd(m + 0x44u), dpu_rd(m + 0x70u), dpu_rd(m + 0x74u));
	}
	/*
	 * Only the interfaces a CTL drives. wuji has one panel on DSI0 (INTF1); INTF2 is DSI1's, whose byte and pixel clocks nothing
	 * turned on, and its status, counters and tear-check read pointer (0x26c, 0xa8, 0x2a4...) run on that clock. pandora_dpu.c read
	 * INTF2 whole on a phone whose rear screen drives it (pandora_dpu.c:286 and 494: VIG2 on CTL1); pudding_dpu.c, one panel like
	 * wuji, read only INTF2's engine and config words. Never confirmed on wuji, and the first suspect for the apfs-103 hang.
	 */
	for (unsigned n = 1u; n <= 2u; n++) {
		const uint32_t i = DPU_INTF(n);
		if (!(intf_used & (1u << n))) {
			WUJI_LOG("wuji dpu: intf%u: no CTL drives it (ctl intf %08x): not read\n", n, intf_used);
			continue;
		}
		if (n == 1u) {
			DPU_NEXT("DPU INTF1 (DSI0)", DPU_MDSS_PA + DPU_INTF(1));
		} else {
			DPU_NEXT("DPU INTF2 (DSI1)", DPU_MDSS_PA + DPU_INTF(2));
		}
		WUJI_LOG("wuji dpu: intf%u: eng %08x cfg %08x cfg2 %08x fmt %08x trig %08x mux %08x st %08x cnt %08x\n",
		    n, dpu_rd(i + INTF_TIMING_EN), dpu_rd(i + 0x4u), dpu_rd(i + 0x60u), dpu_rd(i + 0x90u), dpu_rd(i + 0x84u),
		    dpu_rd(i + 0x25cu), dpu_rd(i + 0x26cu), dpu_rd(i + 0xa8u));
		WUJI_LOG("wuji dpu: intf%u tear: sel %08x check %08x sync %08x height %08x init %08x start %08x rd-ptr %08x autorefresh %08x\n",
		    n, dpu_rd(i + 0x280u), dpu_rd(i + INTF_TEAR_CHECK), dpu_rd(i + 0x288u), dpu_rd(i + 0x28cu), dpu_rd(i + 0x294u),
		    dpu_rd(i + 0x2a0u), dpu_rd(i + 0x2a4u), dpu_rd(i + INTF_AUTOREFRESH));
	}
	/*
	 * The samples and the tear-effect rate read INTF1's counters (the registers pudding_dpu.c:219-222 samples), only while a CTL drives
	 * it; the rate is at most 120 reads of the tear line counter, 1 ms apart (dpu_measure_te).
	 */
	if (intf_used & (1u << 1)) {
		DPU_NEXT("DPU INTF1 counters (tear-effect rate, 1 ms samples)", DPU_MDSS_PA + DPU_INTF(1) + INTF_TEAR_LINE);
		dpu_sample(0u, pipes);
		dpu_te_hz = dpu_measure_te();
		dpu_sample(100u, pipes);
		WUJI_LOG("wuji dpu: tear effect about %u Hz, autorefresh %08x (every %u TE)\n", dpu_te_hz,
		    dpu_rd(DPU_INTF(1) + INTF_AUTOREFRESH), dpu_rd(DPU_INTF(1) + INTF_AUTOREFRESH) & 0xffffu);
	}
	/* Before the SMMU dump below (apfs-108 froze there): its result reaches the log even if the dump hangs. */
	if ((wuji_dpu_flags() & WUJI_F_DPU_PANEL120) && (intf_used & (1u << 1))) {
		dpu_autorefresh_120();
	}
	/* The optional full survey walks firmware tables. Keep normal scanout on
	 * the narrower ownership checks in wuji_dpu_scanout_init. */
	static const char inspect[] __attribute__((section("__DATA_CONST,__const"))) = "wdump";
	uint32_t dump = 0;
	if (PE_parse_boot_argn(inspect, &dump, sizeof(dump)) && dump == 1u) dpu_smmu_dump(fetch, fb);
}

uint32_t
wuji_dpu_te_hz(void)
{
	return dpu_te_hz;
}

/* ---------------- Zero-copy hardware scanout (pudding_dpu.c:304-825) ---------------- */

struct sc_pipe {
	uint32_t rec;
	uint32_t orig_addr;
	uint32_t addr_off;
	uint32_t orig_stride;
	uint8_t sspp;
};

static struct {
	bool ready;
	bool on_panel;
	bool kick;                    /* no autorefresh: every flip is started by CTL_START (dpu_hw_ctl.c trigger_start) */
	vm_offset_t smmu;
	ArmSmmu4KMmio mmio;
	ArmSmmu4KIo io;
	ArmSmmu4KConfig tcfg;
	ArmSmmu4KResult tables;
	ArmSmmu4KContextConfig ctx;
	vm_offset_t tva;
	uint64_t tpa;
	unsigned tnext, bank, smr;
	uint32_t panel_s2cr, cb_off;
	uint32_t ctl, intf, flush_mask;
	unsigned npipes;
	struct sc_pipe pipes[SC_MAX_PIPES];
	bool slot_used[SC_SLOTS];
	uint64_t last_latch, paced, polls;
	uint32_t last_transfer;
	uint64_t shows, latches, latch_us, latch_max_us, timeouts, faults, maps, map_failures;
} sc;

static inline uint32_t
sc_rd(uint32_t off)
{
	return *(volatile uint32_t *)(sc.smmu + off);
}

static inline void
sc_wr(uint32_t off, uint32_t v)
{
	*(volatile uint32_t *)(sc.smmu + off) = v;
	__asm__ volatile ("dsb sy" ::: "memory");
}

/* pudding_dpu.c:347-386 */
static bool
sc_map(uint64_t iova, const uint64_t *pages, uint32_t npages)
{
	const uint64_t pool = sc.tables.root_physical;
	const uint64_t out_limit = 1ull << sc.tcfg.output_bits;
	/* L3 valid page, AttrIndx=0 (MAIR0 0x44 NC), AP=RO, SH=OS, AF=1, nG=1, UXN+PXN (pudding_dpu.c:352) */
	const uint64_t attr = (1u << 11) | (1u << 10) | (2u << 8) | (1u << 7) | (1u << 6) | 3u | (3ull << 53);
	const unsigned in = sc.tcfg.input_bits, start = sc.tables.start_level;
	for (uint32_t i = 0; i < npages; i++) {
		const uint64_t va = iova + 0x1000ull * i;
		const uint64_t page = pages[i];
		if ((page & 0xfffu) != 0u || page >= out_limit) {
			WUJI_LOG("wuji dpu: map bad pa %#llx (oas %u)\n", (unsigned long long)page, sc.tcfg.output_bits);
			return false;
		}
		uint64_t *t = (uint64_t *)sc.tva;
		for (unsigned level = start; level < 3u; level++) {
			const unsigned shift = 39u - 9u * level;
			const unsigned width = level == start ? in - shift : 9u;
			uint64_t *e = &t[(va >> shift) & ((1u << width) - 1u)];
			if (!*e) {
				if (sc.tnext >= SC_TABLE_PAGES) {
					WUJI_LOG("wuji dpu: table pool full at iova %#llx\n", (unsigned long long)va);
					return false;
				}
				*e = (pool + 0x1000ull * sc.tnext++) | 3u;
				clean_dcache64((addr64_t)(pool + ((vm_offset_t)e - sc.tva)), 8u, TRUE);
			}
			t = (uint64_t *)(sc.tva + ((*e & 0xfffffffff000ull) - pool));
		}
		uint64_t *leaf = &t[(va >> 12) & 511u];
		*leaf = (page & 0xfffffffff000ull) | attr;
		clean_dcache64((addr64_t)(pool + ((vm_offset_t)leaf - sc.tva)), 8u, TRUE);
	}
	__asm__ volatile ("dsb sy" ::: "memory");
	ArmSmmu4KProgramResult r;
	return ArmSmmu4KInvalidateAllOwnedContext(&sc.io, sc.bank, &sc.ctx, 1000u, &r) == ArmSmmu4KSuccess;
}

/* pudding_dpu.c:388-411 */
static void
sc_unmap(uint64_t iova, uint32_t npages)
{
	const uint64_t pool = sc.tables.root_physical;
	const unsigned in = sc.tcfg.input_bits, start = sc.tables.start_level;
	for (uint32_t i = 0; i < npages; i++) {
		const uint64_t va = iova + 0x1000ull * i;
		uint64_t *t = (uint64_t *)sc.tva;
		for (unsigned level = start; level < 3u && t; level++) {
			const unsigned shift = 39u - 9u * level;
			const unsigned width = level == start ? in - shift : 9u;
			const uint64_t e = t[(va >> shift) & ((1u << width) - 1u)];
			t = e ? (uint64_t *)(sc.tva + ((e & 0xfffffffff000ull) - pool)) : NULL;
		}
		if (t) {
			t[(va >> 12) & 511u] = 0;
			clean_dcache64((addr64_t)(pool + ((vm_offset_t)&t[(va >> 12) & 511u] - sc.tva)), 8u, TRUE);
		}
	}
	__asm__ volatile ("dsb sy" ::: "memory");
	ArmSmmu4KProgramResult r;
	(void)ArmSmmu4KInvalidateAllOwnedContext(&sc.io, sc.bank, &sc.ctx, 1000u, &r);
}

/* pudding_dpu.c:413-424 (25 ms at most) */
static bool
sc_flush_idle(void)
{
	for (unsigned i = 0; i < 250u; i++) {
		if ((dpu_rd(DPU_CTL(sc.ctl) + CTL_FLUSH) & sc.flush_mask) == 0u) {
			return true;
		}
		delay(100);
	}
	return false;
}

static void
sc_commit(void)
{
	__asm__ volatile ("dsb sy" ::: "memory");
	dpu_wr(DPU_CTL(sc.ctl) + CTL_FLUSH, sc.flush_mask);
	if (sc.kick) {
		__asm__ volatile ("dsb sy" ::: "memory");
		dpu_wr(DPU_CTL(sc.ctl) + CTL_START, 1u);
	}
	__asm__ volatile ("dsb sy" ::: "memory");
}

/* pudding_dpu.c:426-437 */
static void
sc_restore_panel_pipes(void)
{
	for (unsigned p = 0; p < sc.npipes; p++) {
		dpu_wr(sc.pipes[p].rec + SC_SRC0_ADDR, sc.pipes[p].orig_addr);
		dpu_wr(sc.pipes[p].rec + SC_YSTRIDE0, sc.pipes[p].orig_stride);
	}
	sc_commit();
	sc.on_panel = true;
}

/* pudding_dpu.c:439-668, with REC1 rectangles (DMA multirect) and the command-mode kick decided from the autorefresh configuration. */
int
wuji_dpu_scanout_init(uint64_t fb_pa, uint64_t fb_bytes, uint32_t w, uint32_t h)
{
	if (sc.ready) {
		return 0;
	}
	if (!(wuji_dpu_flags() & WUJI_F_DPU_SCANOUT)) {
		return ENOTSUP;
	}
	/* The GPU copy path can retire immediately. Direct scanout needs the
	 * compositor to wait for native_legacy_gpu_complete after the latch. */
	static const char retire[] __attribute__((section("__DATA_CONST,__const"))) = "early-retire";
	uint32_t early = 1;
	if (!PE_parse_boot_argn(retire, &early, sizeof(early)) || early != 0u ||
	    (wuji_dpu_flags() & WUJI_F_DPU_NOFENCE)) {
		WUJI_LOG("wuji dpu: direct requires early-retire=0 and GPU fences, keeping copy\n");
		return ENOTSUP;
	}
	if (!dpu_mapped()) {
		return ENOMEM;
	}
	if (!sc.smmu) {
		static const char what[] __attribute__((section("__DATA_CONST,__const"))) = "apps SMMU (scanout bank)";
		dpu_next(what, DPU_SMMU_PA);
		sc.smmu = dpu_map(DPU_SMMU_PA, SC_SMMU_BYTES);
	}
	if (!sc.smmu) {
		WUJI_LOG("wuji dpu: scanout map failed: GPU copy stays\n");
		return ENOMEM;
	}

	/* 1. The active CTL driving INTF1 / DSI0 (pudding_dpu.c:470-491). */
	uint32_t found_ctl = ~0u, found_intf = 1u;
	for (unsigned n = 0; n < 6u; n++) {
		const uint32_t intf = dpu_rd(DPU_CTL(n) + CTL_INTF_ACTIVE), fetch = dpu_rd(DPU_CTL(n) + CTL_FETCH_ACTIVE);
		if ((intf & (1u << 1)) && fetch != 0u) {
			found_ctl = n;
			found_intf = 1u;
			break;
		}
		if (found_ctl == ~0u && intf != 0u && fetch != 0u) {
			found_ctl = n;
			found_intf = (intf & (1u << 2)) ? 2u : 1u;
		}
	}
	if (found_ctl != 0 || found_intf != 1u) {
		WUJI_LOG("wuji dpu: scanout: no active CTL: GPU copy stays\n");
		return ENODEV;
	}
	sc.ctl = found_ctl;
	sc.intf = found_intf;

	/* 2. Its pipes' rectangles that read the boot framebuffer (pudding_dpu.c:493-528; REC1 too). */
	const uint32_t ctl_fetch = dpu_rd(DPU_CTL(sc.ctl) + CTL_FETCH_ACTIVE);
	const uint64_t min_fb_bytes = MAX(fb_bytes, (uint64_t)w * (uint64_t)h * 4ull);
	sc.npipes = 0;
	sc.flush_mask = CTL_ACTIVE_BIT;
	for (unsigned p = 0; p < DPU_NSSPP && sc.npipes < SC_MAX_PIPES; p++) {
		if ((ctl_fetch & (1u << dpu_sspp[p].fetch_bit)) == 0u) {
			continue;
		}
		for (unsigned r = 0; r < 2u && sc.npipes < SC_MAX_PIPES; r++) {
			const uint32_t rec = DPU_MDP + dpu_sspp[p].base + (r ? DPU_REC1 : DPU_REC0);
			const uint32_t a = dpu_rd(rec + SC_SRC0_ADDR), cur = dpu_rd(rec + SC_CURRENT0);
			const uint32_t ref = a ? a : cur;
			const uint32_t st_reg = dpu_rd(rec + SC_YSTRIDE0), stride = st_reg & 0xffffu;
			if (r && dpu_rd(rec + SC_SRC_SIZE) == 0u) {
				continue;
			}
			if (ref < fb_pa || ref >= fb_pa + min_fb_bytes || stride < 4u || (uint64_t)ref - fb_pa >= stride) {
				continue;
			}
			sc.pipes[sc.npipes++] = (struct sc_pipe){ rec, ref, (uint32_t)((uint64_t)ref - fb_pa), st_reg, (uint8_t)p };
			sc.flush_mask |= 1u << dpu_sspp[p].flush_bit;
		}
	}
	if (sc.npipes != 2u) {
		WUJI_LOG("wuji dpu: scanout: no pipe on ctl%u (fetch %08x) reads fb %#llx: GPU copy stays\n", sc.ctl, ctl_fetch,
		    (unsigned long long)fb_pa);
		return ENODEV;
	}

	/* 3. Everything any pipe reads now stays mapped one to one (pudding_dpu.c:530-556). */
	uint64_t lo = fb_pa, hi = fb_pa + min_fb_bytes;
	for (unsigned p = 0; p < DPU_NSSPP; p++) {
		for (unsigned r = 0; r < 2u; r++) {
			const uint32_t q = DPU_MDP + dpu_sspp[p].base + (r ? DPU_REC1 : DPU_REC0);
			const uint32_t ra = dpu_rd(q + SC_SRC0_ADDR), rs = dpu_rd(q + SC_YSTRIDE0) & 0xffffu, rh = dpu_rd(q + SC_SRC_SIZE) >> 16;
			if (ra != 0u && rs != 0u && rh != 0u && rh <= 4096u) {
				const uint64_t rend = (uint64_t)ra + (uint64_t)rs * (uint64_t)rh;
				if (rend <= 0x100000000ull && rend > (uint64_t)ra) {
					if (ra < lo && (lo - ra) <= (32ull << 20)) {
						lo = ra;
					}
					if (rend > hi && (rend - hi) <= (32ull << 20)) {
						hi = rend;
					}
				}
			}
		}
	}
	lo &= ~0xfffull;
	hi = (hi + 0xfffu) & ~0xfffull;
	if (hi > 0x100000000ull || (hi - lo) > (64ull << 20) ||
	    (hi > SC_SLOT_BASE && lo < SC_SLOT_BASE + (uint64_t)SC_SLOTS * SC_SLOT_BYTES)) {
		WUJI_LOG("wuji dpu: scanout: bad panel range %#llx..%#llx: GPU copy stays\n", (unsigned long long)lo, (unsigned long long)hi);
		return ENODEV;
	}

	/* Command mode: autorefresh latches flushed registers at the next TE (pandora_dpu.c:295-296); without it every flip is kicked. */
	const uint32_t ar = dpu_rd(DPU_INTF(sc.intf) + INTF_AUTOREFRESH);
	const bool video = (dpu_rd(DPU_INTF(sc.intf) + INTF_TIMING_EN) & 1u) != 0u;
	sc.kick = !video && (ar & AUTOREFRESH_EN) == 0u;
	if (video || ar != (AUTOREFRESH_EN | 1u) || fb_pa != 0xfc800000ull || fb_bytes != 16384000ull ||
		w != 1600u || h != 2560u || sc.pipes[0].sspp != 0 || sc.pipes[1].sspp != 1 ||
		sc.pipes[0].addr_off || sc.pipes[1].addr_off ||
		sc.pipes[0].orig_stride != 6400u || sc.pipes[1].orig_stride != 6400u) {
		WUJI_LOG("wuji dpu: unexpected active mode, keeping copy\n");
		return ENODEV;
	}

	/* 4. The display stream's SMR / S2CR / bank (pudding_dpu.c:558-591). */
	const uint32_t id0 = sc_rd(0x20u), id1 = sc_rd(0x24u), id2 = sc_rd(0x28u), nsmr = id0 & 0xffu;
	const uint64_t page = (id1 & (1u << 31)) ? 0x10000ull : 0x1000ull;
	const uint64_t numpage = 1ull << (((id1 >> 28) & 7u) + 1u);
	sc.smr = ~0u;
	for (unsigned i = 0; i < nsmr; i++) {
		const uint32_t smr = sc_rd(0x800u + 4u * i), s2cr = sc_rd(0xc00u + 4u * i);
		if (!(smr & SC_SMR_VALID) || ((DPU_SID ^ smr) & ~(smr >> 16) & 0x7fffu) != 0u) {
			continue;
		}
		sc.smr = i;
		sc.panel_s2cr = s2cr;
		if ((smr & 0x7fffu) == DPU_SID && ((smr >> 16) & 0x7fffu) == 0x2u) {
			break;
		}
	}
	/* Only accept the exact MDSS handoff observed on this board. */
	if (sc.smr == ~0u || sc_rd(0x800u + 4u * sc.smr) != 0x80020800u ||
		(sc.panel_s2cr & 0x300ffu) != 2u || (id1 & 0xffu) <= 2u) {
		WUJI_LOG("wuji dpu: scanout: no translating SMR for %#x (smr %u s2cr %08x): GPU copy stays\n", DPU_SID, sc.smr, sc.panel_s2cr);
		return ENODEV;
	}
	sc.bank = sc.panel_s2cr & 0xffu;
	sc.cb_off = (uint32_t)(numpage * page + sc.bank * page);
	if (sc.cb_off + 0x1000u > SC_SMMU_BYTES) {
		return ENODEV;
	}
	DPU_NEXT("MDSS bank 2 ownership", DPU_SMMU_PA + sc.cb_off);
	const uint32_t was_sctlr = sc_rd(sc.cb_off), was_actlr = sc_rd(sc.cb_off + 4u);
	const uint32_t was_cbar = sc_rd((uint32_t)(page + 4u * sc.bank)), was_cba2r = sc_rd((uint32_t)(page + 0x800u + 4u * sc.bank));
	WUJI_LOG("wuji dpu: bank %u before sctlr %08x cbar %08x cba2r %08x\n", sc.bank, was_sctlr, was_cbar, was_cba2r);
	if ((was_sctlr & 1u) || ((was_cbar >> 16) & 3u) != 1u) {
		WUJI_LOG("wuji dpu: scanout: bank %u already translating (sctlr %08x): GPU copy stays\n", sc.bank, was_sctlr);
		return ENODEV;
	}
	/*
	 * An ASID no other translating bank uses (WujiWifi.c wifi_dma's bank scan, pudding_wifi.c:878-975). Every stage-1 bank that
	 * ArmSmmu4K programs has VMID 0 (ArmSmmu4KContext.c: cbar 0x1f300), so two banks with one ASID share TLB entries and each
	 * other's TLBIASID; pudding_dpu.c:621 fixed ASID 1, which Wi-Fi (lowest free from 1) or a firmware bank may already hold.
	 */
	uint64_t asid_used[4] = { 0, 0, 0, 0 };
	for (unsigned b = 0; b < (id1 & 0xffu); b++) {
		const uint64_t off = numpage * page + b * page;
		if (b == sc.bank || off + 0x1000u > SC_SMMU_BYTES || !(sc_rd((uint32_t)off) & 1u)) {
			continue;
		}
		const uint32_t used = sc_rd((uint32_t)off + 0x24u) >> 16;   /* TTBR0[63:48] */
		if (used < 256u) {
			asid_used[used / 64u] |= 1ull << (used % 64u);
		}
	}
	unsigned asid = 1u;
	while (asid < 256u && ((asid_used[asid / 64u] >> (asid % 64u)) & 1u)) {
		asid++;
	}
	if (asid == 256u) {
		WUJI_LOG("wuji dpu: scanout: no free ASID: GPU copy stays\n");
		return EBUSY;
	}

	/* 5. 1 MiB contiguous table pool, panel memory one to one (pudding_dpu.c:593-617). */
	if (!sc.tva && kmem_alloc_contig(kernel_map, &sc.tva, SC_TABLE_PAGES * 0x1000u, PAGE_MASK, 0, 0,
	    KMA_DATA | KMA_ZERO | KMA_PERMANENT, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		sc.tva = 0;
		WUJI_LOG("wuji dpu: scanout: table pool alloc failed: GPU copy stays\n");
		return ENOMEM;
	}
	sc.tpa = ptoa_64(pmap_find_phys(kernel_pmap, (addr64_t)sc.tva));
	static const uint8_t oas_bits[16] __attribute__((section("__DATA_CONST,__const"))) = { 32u, 36u, 40u, 42u, 44u, 48u };
	const unsigned oas = MIN(((id2 >> 4) & 15u) < 6u ? oas_bits[(id2 >> 4) & 15u] : 32u, 40u);
	sc.tcfg = (ArmSmmu4KConfig){ 32u, oas, sc.tpa, (size_t)((hi - lo) / 0x1000u) };
	const ArmSmmu4KRange panel = { lo, lo, hi - lo, ArmSmmu4KRead, 0u, 2u };
	ArmSmmu4KStatus st = ArmSmmu4KBuild(&sc.tcfg, &panel, 1u, (uint64_t *)sc.tva, SC_TABLE_PAGES, &sc.tables);
	if (st != ArmSmmu4KSuccess) {
		WUJI_LOG("wuji dpu: scanout: ArmSmmu4KBuild failed (%d): GPU copy stays\n", (int)st);
		return EINVAL;
	}
	sc.tnext = (unsigned)sc.tables.table_pages;
	clean_dcache64((addr64_t)sc.tpa, SC_TABLE_PAGES * 0x1000u, TRUE);
	sc.mmio.mapping = (volatile unsigned char *)sc.smmu;
	sc.mmio.bytes = SC_SMMU_BYTES;
	if (ArmSmmu4KBindMmio(&sc.mmio, &sc.io) != ArmSmmu4KSuccess) {
		return EIO;
	}
	WUJI_LOG("wuji dpu: scanout init: ctl%u intf%u %u rects flush %08x mode %u (0 autorefresh 1 kick 2 video) panel %#llx..%#llx bank %u asid %u tables %zu oas %u\n",
	    sc.ctl, sc.intf, sc.npipes, sc.flush_mask, sc.kick ? 1u : (video ? 2u : 0u),
	    (unsigned long long)lo, (unsigned long long)hi, sc.bank, asid, sc.tables.table_pages, oas);
	for (unsigned p = 0; p < sc.npipes; p++) {
		WUJI_LOG("wuji dpu: scanout rect %u: %s at %#x addr %08x (+%u) stride %08x\n", p, dpu_sspp[sc.pipes[p].sspp].name,
		    sc.pipes[p].rec, sc.pipes[p].orig_addr, sc.pipes[p].addr_off, sc.pipes[p].orig_stride);
	}

	/* 6. Translation on, then 100 ms of zero faults and a live panel, or everything back (pudding_dpu.c:619-668). */
	const uint32_t intf_base = DPU_INTF(sc.intf);
	const uint32_t f0 = dpu_rd(intf_base + INTF_FRAME_COUNT), l0 = dpu_rd(intf_base + INTF_LINE_COUNT);
	const uint32_t tear0 = dpu_rd(intf_base + INTF_TEAR_LINE);
	const uint32_t cur0 = dpu_rd(sc.pipes[0].rec + SC_CURRENT0);
	sc_wr(sc.cb_off + 4u, SC_ACTLR);
	sc.ctx = (ArmSmmu4KContextConfig){ &sc.tcfg, NULL, &sc.tables, NULL, id0, id2, asid, 0u, 0u, 0u, 0u };
	ArmSmmu4KProgramResult prog;
	st = ArmSmmu4KProgramDisabledContext(&sc.io, sc.bank, &sc.ctx, 1000u, &prog);
	if (sc.kick) {
		/* Nothing refreshes by itself: one frame of the unchanged panel memory through the new tables proves the path. */
		dpu_wr(DPU_CTL(sc.ctl) + CTL_START, 1u);
	}
	IOSleep(100);
	const uint32_t fsr = sc_rd(sc.cb_off + 0x58u);
	const uint32_t f1 = dpu_rd(intf_base + INTF_FRAME_COUNT), l1 = dpu_rd(intf_base + INTF_LINE_COUNT);
	const uint32_t tear1 = dpu_rd(intf_base + INTF_TEAR_LINE);
	const bool alive = f1 != f0;
	WUJI_LOG("wuji dpu: bank %u 100ms: st %d sctlr %08x ttbr0 %#llx fsr %08x far %08x%08x f %u->%u l %u->%u t %u->%u cur %08x->%08x\n",
	    sc.bank, (int)st, prog.readback.sctlr, (unsigned long long)prog.readback.ttbr0, fsr, sc_rd(sc.cb_off + 0x64u),
	    sc_rd(sc.cb_off + 0x60u), f0, f1, l0, l1, tear0, tear1, cur0, dpu_rd(sc.pipes[0].rec + SC_CURRENT0));
	if (st != ArmSmmu4KSuccess || (fsr & SC_FSR_FAULT) != 0u || !alive) {
		sc_wr(sc.cb_off, was_sctlr);
		sc_wr(sc.cb_off + 4u, was_actlr);
		sc_wr((uint32_t)(page + 4u * sc.bank), was_cbar);
		sc_wr((uint32_t)(page + 0x800u + 4u * sc.bank), was_cba2r);
		if (fsr) {
			sc_wr(sc.cb_off + 0x58u, fsr);
		}
		WUJI_LOG("wuji dpu: scanout rollback: bank %u restored (sctlr %08x): GPU copy stays\n", sc.bank, sc_rd(sc.cb_off));
		return EIO;
	}
	sc.on_panel = true;
	WUJI_LOG("wuji dpu: verified early-retire=0, GPU fences, two 6400-byte pipes, paced poll 7300 us\n");
	sc.ready = true;
	WUJI_LOG("wuji dpu: scanout READY on bank %u (%u rects, flush %08x)\n", sc.bank, sc.npipes, sc.flush_mask);
	return 0;
}

/* pudding_dpu.c:670-689 */
uint32_t
wuji_dpu_map(const uint64_t *pages, uint32_t npages)
{
	if (!sc.ready || !pages || npages == 0u || npages > SC_SLOT_BYTES / 0x1000u) {
		return 0;
	}
	for (unsigned i = 0; i < SC_SLOTS; i++) {
		if (!sc.slot_used[i]) {
			const uint32_t iova = SC_SLOT_BASE + i * SC_SLOT_BYTES;
			if (!sc_map(iova, pages, npages)) {
				sc_unmap(iova, npages);
				sc.map_failures++;
				return 0;
			}
			sc.slot_used[i] = true;
			sc.maps++;
			return iova;
		}
	}
	sc.map_failures++;
	return 0;
}

/* pudding_dpu.c:691-702 */
void
wuji_dpu_unmap(uint32_t iova, uint32_t npages)
{
	if (!sc.smmu || !sc.tva || iova < SC_SLOT_BASE || iova >= SC_SLOT_BASE + SC_SLOTS * SC_SLOT_BYTES) {
		return;
	}
	if (sc.ready) {
		sc_unmap(iova, npages);
	}
	sc.slot_used[(iova - SC_SLOT_BASE) / SC_SLOT_BYTES] = false;
}

/* pudding_dpu.c:704-720 */
bool
wuji_dpu_show(uint32_t addr, uint32_t stride)
{
	if (!sc.ready || addr < SC_SLOT_BASE || stride < 4u || stride >= 0x10000u || !sc_flush_idle()) {
		return false;
	}
	for (unsigned p = 0; p < sc.npipes; p++) {
		dpu_wr(sc.pipes[p].rec + SC_SRC0_ADDR, addr + sc.pipes[p].addr_off);
		dpu_wr(sc.pipes[p].rec + SC_YSTRIDE0, (sc.pipes[p].orig_stride & ~0xffffu) | (stride & 0xffffu));
	}
	sc_commit();
	sc.on_panel = false;
	sc.shows++;
	return true;
}

/* pudding_dpu.c:722-735 */
bool
wuji_dpu_panel(void)
{
	if (!sc.ready || sc.on_panel) {
		return true;
	}
	if (!sc_flush_idle()) {
		return false;
	}
	sc_restore_panel_pipes();
	return true;
}

/* pudding_dpu.c:737-750 */
static bool
sc_pipes_at(uint32_t addr)
{
	if ((dpu_rd(DPU_CTL(sc.ctl) + CTL_FLUSH) & sc.flush_mask) != 0u) {
		return false;
	}
	for (unsigned p = 0; p < sc.npipes; p++) {
		const uint32_t want = addr ? (addr + sc.pipes[p].addr_off) : sc.pipes[p].orig_addr;
		if (dpu_rd(sc.pipes[p].rec + SC_CURRENT0) != want) {
			return false;
		}
	}
	return true;
}

/* pudding_dpu.c:752-799: wait for the latch; an SMMU fault puts the panel memory back and turns the scanout off for good. */
bool
wuji_dpu_wait(uint32_t addr, uint32_t limit_ms)
{
	if (!sc.ready) {
		return addr == 0u;
	}
	const uint64_t t0 = mach_absolute_time();
	uint64_t span, lead;
	clock_interval_to_absolutetime_interval(limit_ms, NSEC_PER_MSEC, &span);
	clock_interval_to_absolutetime_interval(7300, NSEC_PER_USEC, &lead);
	const uint64_t target = sc.last_latch + lead;
	const uint64_t end = t0 + span;
	/* The flush has already been issued. Only defer polling, never the
	 * commit or the GPU fence. Drop phase after a gap or panel restore. */
	const bool pace = addr && sc.last_latch && t0 < target && target < end &&
	    sc.last_transfer == wuji_dpu_transfers();
	sc.last_latch = 0;
	for (unsigned step = 0; ; step++) {
		sc.polls++;
		const uint32_t fsr = sc_rd(sc.cb_off + 0x58u);
		if (fsr & SC_FSR_FAULT) {
			sc.faults++;
			WUJI_LOG("wuji dpu: FAULT fsr %08x far %08x%08x fsynr0 %08x shows %llu: back to the GPU copy\n",
			    fsr, sc_rd(sc.cb_off + 0x64u), sc_rd(sc.cb_off + 0x60u), sc_rd(sc.cb_off + 0x68u), (unsigned long long)sc.shows);
			sc_wr(sc.cb_off + 0x58u, fsr);
			sc_restore_panel_pipes();
			__atomic_store_n(&sc.ready, false, __ATOMIC_RELEASE);
			return false;
		}
		if (sc_pipes_at(addr)) {
			uint64_t ns = 0;
			const uint64_t now = mach_absolute_time();
			absolutetime_to_nanoseconds(now - t0, &ns);
			const uint64_t us = ns / 1000u;
			if (addr && step) {
				sc.last_transfer = wuji_dpu_transfers();
				sc.last_latch = now;
			}
			sc.latches++;
			sc.latch_us += us;
			if (us > sc.latch_max_us) {
				sc.latch_max_us = us;
			}
			return true;
		}
		const uint64_t now = mach_absolute_time();
		if (now >= end) break;
		if (!step && pace && now < target) {
			sc.paced++;
			clock_delay_until(target);
			continue;
		}
		/* About 1 ms before the predicted TE, check at 40 us intervals.
		 * Use a coarse poll outside that band if phase is unknown. */
		delay(pace && now < target + lead / 4 ? 40 : (step < 12 ? 50 : 200));
	}
	sc.timeouts++;
	if (sc.timeouts <= 4u) {
		const uint32_t want0 = addr ? (addr + sc.pipes[0].addr_off) : sc.pipes[0].orig_addr;
		WUJI_LOG("wuji dpu: wait timeout #%llu want %08x cur0 %08x fl %08x tear %u shows %llu\n", (unsigned long long)sc.timeouts,
		    want0, dpu_rd(sc.pipes[0].rec + SC_CURRENT0), dpu_rd(DPU_CTL(sc.ctl) + CTL_FLUSH),
		    dpu_rd(DPU_INTF(sc.intf) + INTF_TEAR_LINE), (unsigned long long)sc.shows);
	}
	/* The first flips never latching: the hardware does not take them; back to the panel memory for good (pudding_dpu.c:791-797). */
	if (addr != 0u && sc.shows <= 2u) {
		WUJI_LOG("wuji dpu: first flip did not latch: scanout off\n");
		sc_restore_panel_pipes();
		__atomic_store_n(&sc.ready, false, __ATOMIC_RELEASE);
	}
	return false;
}

bool
wuji_dpu_ready(void)
{
	return sc.ready;
}

bool
wuji_dpu_on_panel(void)
{
	return !sc.ready || sc.on_panel;
}

void
wuji_dpu_counts(uint64_t out[10])
{
	out[0] = sc.shows;
	out[1] = sc.latches;
	out[2] = sc.latch_us;
	out[3] = sc.latch_max_us;
	out[4] = sc.timeouts;
	out[5] = sc.faults;
	out[6] = sc.maps;
	out[7] = sc.map_failures;
	out[8] = sc.paced;
	out[9] = sc.polls;
}

uint32_t
wuji_dpu_transfers(void)
{
	return dpu_rd(DPU_INTF(1) + INTF_FRAME_COUNT);
}

// One pinned, read-only MDSS mapping for DSI0. Never borrow a firmware or
// audio buffer, or truncate an XNU physical address into the 32-bit base.
typedef bool (*wuji_packet_fn)(const uint32_t *, uint32_t);
extern bool wuji_backlight_dma_probe(uint32_t, wuji_packet_fn);
static vm_offset_t packet_va;
static uint64_t packet_pa;
static bool
dpu_packet_write(const uint32_t *words, uint32_t count)
{
	if (!packet_va || !__atomic_load_n(&sc.ready, __ATOMIC_ACQUIRE) ||
		!words || count != 2u || (sc_rd(sc.cb_off + 0x58u) & SC_FSR_FAULT)) return false;
	__builtin_memcpy((void *)packet_va, words, 8);
	clean_dcache64((addr64_t)packet_pa, 8u, TRUE);
	__asm__ volatile ("dsb sy" ::: "memory");
	return true;
}

void
wuji_dpu_command_init(void)
{
	static const char arg[] __attribute__((section("__DATA_CONST,__const"))) = "wdma";
	uint32_t on = 0;
	if (!PE_parse_boot_argn(arg, &on, sizeof(on)) || on != 1u || !sc.ready || packet_va) return;
	if (kmem_alloc_contig(kernel_map, &packet_va, 4096, PAGE_MASK, 0, 0,
		KMA_DATA | KMA_ZERO | KMA_PERMANENT, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		WUJI_LOG("wuji dsi: no packet page, retaining FIFO\n");
		return;
	}
	packet_pa = ptoa_64(pmap_find_phys(kernel_pmap, (addr64_t)packet_va));
	// Reserve before publishing the presenter, never recycle the command slot.
	const uint32_t dma = packet_pa ? wuji_dpu_map(&packet_pa, 1) : 0;
	const bool ok = dma && wuji_backlight_dma_probe(dma, dpu_packet_write);
	const uint32_t fsr = sc_rd(sc.cb_off + 0x58u);
	WUJI_LOG("wuji dsi: NOP dma %#x done %u fsr %08x\n", dma, (unsigned)ok, fsr);
	// Do not discard faults. The next flip checks FSR before accepting the page.
	if (fsr & SC_FSR_FAULT) {
		sc.faults++;
		sc_wr(sc.cb_off + 0x58u, fsr);
		__atomic_store_n(&sc.ready, false, __ATOMIC_RELEASE);
	}
}
