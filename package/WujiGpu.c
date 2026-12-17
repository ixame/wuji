/*
 * wuji (Lenovo Y700 TB324ZC, SM8850, iPadOS 27 24A446): UniXNU-pudding's scripts/pudding_gpu.c (Xiaomi 17, same SoC and
 * Adreno 840v2; itself data-a-live's wsl/pandora_gpu.c), taken as it is. wuji's own DT agrees with every table here:
 * qcom,kgsl-3d0@3d00000 chipid 0x44050a01, kgsl-smmu@3da0000, gmu@3d37000, gpu_microcode_region@9959a000 (8 KiB), the
 * same qcom,gmu-freq-table and qcom,bus-table-ddr; its speed bin 0x111 has the 0xfc levels below plus 1300 MHz (0x1c4).
 * Firmware: the tablet's gen80200_sqe.fw and gen80200_aqe.fw are byte-identical to pudding's; gen80200_gmu.bin is a
 * different build (112510 bytes), gen80200_zap.mbn is Lenovo's. Changes: include paths, the firmware header, level 0
 * (off) when no boot-arg is given.
 * wuji realignment: ArmSmmu4K is the catalog kit (UniXNU components.toml ArmSmmu4K 83969cd, kits/ArmSmmu4K, as myron's
 * build-native-legacy-display.py compiles it) instead of a vendored 4d0d659 copy; an unmap's per-page TLB maintenance is the kit's
 * ArmSmmu4KSyncContextTlbPages (as the kit's own ArmSmmu4KLive unmap uses it: up to ArmSmmu4KTlbPageLimit pages one by one, else
 * the ASID); the GPU interrupt (pudding 0216) is attached by
 * default (WujiGpuPerf.c, armcpu_spi_attach as sheng GpuPowerProbe.cpp and myron MyronGpuPower.cpp), pandora_gpu_irq=0 polls.
 */
/*
 * PANDORA Adreno 840 bring-up (docs/GPU_PLAN.md, docs/GPU_PORT_MAP.md), boot-arg pandora_gpu=N.
 *
 * Level 1 (patch 0162): read only, nothing is written. A block is read only when the one it
 * hangs off is powered and clocked, because reading GPUCC, the GPU SMMU or the GMU while
 * their supply or clock is off can stall the bus and reset the phone:
 *   GCC (always on)
 *   -> GPUCC, if gcc_gpu_cfg_ahb is enabled
 *   -> GPU SMMU, if the CX GDSC is on and the SMMU vote clock runs (one SMR/S2CR at a time)
 *   -> GMU state, if the CX GDSC is on and gpu_cc_ahb and gpu_cc_cx_gmu run.
 * cmd-db (shared memory, no clock) gives the RPMh resources the GMU votes will use.
 * Before each risky read a line goes to the log and the thread waits for the log thread
 * (every 3 s) to put it on disk, so a reset still shows how far it got.
 *
 * Level 2 (patch 0163): after the level 1 reads, power the CX side the way Linux gdsc.c and
 * clk-branch.c do (gpu1 log: fastboot leaves the CX GDSC collapsed, wait values and
 * RETAIN_FF already set): clear SW_COLLAPSE in the CX GDSCR and poll PWR_ON in its
 * gds_hw_ctrl; enable the SMMU vote clock and gpu_cc_ahb and poll CLK_OFF; then the level 1
 * SMMU and GMU reads again under the same gating. The GMU clocks stay off (level 3).
 * (gpu2 log: CX on, all 24 SMRs free, GMU held in reset and idle, GMU clock on XO.)
 *
 * Level 3 (patch 0164): what Linux and KGSL gen8 do between the GMU clocks and the GMU
 * boot, without PLL0 (the GMU keeps its 19.2 MHz XO clock for now): the GPU votes on
 * GPLL0 (GCC 0x52000 bits 15/16), then SCM GPU_INIT_REGS (SIP svc 0x28 cmd 1, one
 * argument: ALWAYS_EN | TSENSE_EN = 0x9, bits from include/linux/firmware/qcom/qcom_scm.h),
 * after asking whether the call exists; then GPUCC and the GMU state are read again.
 * (gpu3 log: the call exists and returns 0.)
 *
 * Level 4 (patch 0165, "4a"): the GMU's own SMMU context on the GPU SMMU, the GMU still held
 * in reset. Five physically contiguous buffers at Linux's fixed GMU addresses (a6xx_gmu_init:
 * icache 0x4000 16 MiB-16 KiB, dummy 0x60000000, log and hfi after it, debug 0x60400000),
 * native 4 KiB stage-1 tables built by UniXNU's ArmSmmu4K (MIT, bsd/dev/adreno/), ACTLR 0x32b
 * from the phone's DT for the GMU stream, the context programmed, read back and enabled by
 * ArmSmmu4K, then stream ID 5 routed to it through a free stream-match slot.
 * (gpu4 log: context enabled and read back, slot 2 = SID 5 -> bank 1, no fault.)
 *
 * Level 5 (patch 0166, "4b"): the GMU cold start of Linux a6xx_gmu_fw_start() on the a8xx
 * path (drivers/gpu/drm/msm/adreno/a6xx_gmu.c), checked line by line against that source:
 * FAL veto, firmware blocks (gen80200_gmu.bin from the pinned pack) into ITCM/DTCM registers
 * and the icache/dummy buffers, HFI queue table (a6xx_hfi_init), FW_INIT_RESULT/BOOT_CONFIG/
 * HFI table/AHB fence/CM3_CFG/GENERAL_10 chip id/GENERAL_8 log, a840 GBIF (a6xx_catalog.c),
 * MRC_GBIF_QOS_CTRL, power config, then a6xx_gmu_start (reset release, FW_INIT_RESULT poll)
 * and a6xx_gmu_hfi_start (HFI_CTRL_INIT, HFI_CTRL_STATUS poll). No HFI message is sent yet.
 * (gpu5 log: FW_INIT_RESULT 0x100, HFI ready, the GMU writes its log buffer.)
 *
 * Level 6 (patch 0167, "4c" first message): the HFI transport of a6xx_hfi.c (queue write with
 * 0xfafafafa padding to 4 dwords, doorbell, MSGQ poll, response read with sequence match;
 * plus cache maintenance, since the CPU maps the hfi buffer cacheable and the GMU does not)
 * and the a8xx perf table HFI_H2F_MSG_TABLE (a8xx_hfi_send_perf_table): GPU levels of the
 * phone's speed bin 0xfc and the GMU frequency table from its DT, votes built as
 * a6xx_gmu_rpmh_arc_votes_init / a6xx_gmu_rpmh_dep_votes_init from cmd-db's level lists.
 * (gpu6 log: the GMU acked the perf table, error 0.)
 *
 * Level 7 (patch 0168): the rest of a6xx_hfi_start: the bandwidth table HFI_H2F_MSG_BW_TABLE
 * (a6xx_generate_bw_table with a6xx_gmu_rpmh_bw_votes_init's BCM votes for a840's SH0/MC0/ACV,
 * CN0 for the CX path; the levels are the phone DT's qcom,bus-table-ddr, as KGSL builds them),
 * then HFI_H2F_MSG_CORE_FW_START and HFI_H2F_MSG_START. ACD and IFPC stay off.
 * (gpu7 log: all three acked; GX still off, PWR_CLK_STATUS 3.)
 *
 * Level 8 (patch 0169): GX on. The OOB GPU_SET handshake of a6xx_gmu_set_oob (non-legacy:
 * request bit 30, ack bit 31, ack cleared), then a6xx_hfi_set_freq's HFI_H2F_MSG_GX_BW_PERF_VOTE
 * with the lowest levels (perf index 1 = 160 MHz, bw index 1) where Linux starts at the top,
 * then a8xx_gmu_gx_is_on (PWR_CLK_STATUS & 3 == 0); only then RBBM_STATUS (A8XX 0x012) is
 * read from the GPU's own registers. a6xx_gmu_clear_oob (bit 31) at the end.
 * (gpu8 log: no OOB ack within 10 ms, GMU2HOST_INTR_INFO 0.) Patch 0170: Linux's order
 * instead: a6xx_gmu_resume, after a6xx_hfi_start, clears GMU2HOST_INTR, sets its mask to
 * ~CM3_FAULT and sends the GX vote (a6xx_gmu_set_initial_freq); the OOB GPU_SET comes later,
 * from a8xx hw_init. Here: interrupts, vote, then OOB with 100 ms (the GMU runs on XO).
 * (gpu8b log: vote acked, OOB acked, PWR_CLK_STATUS 0, RBBM_STATUS 1.)
 *
 * Level 9 (patch 0171): the GPU's own SMMU context (stream 0 = gfx3d_user, context bank 0 as
 * arm-smmu-qcom gives the Adreno, ACTLR 0x32b) with a ring, the SQE (gen80200_sqe.fw without
 * its first word, as adreno_fw_create_bo loads it) and a scratch page mapped; the SMMU code
 * is the level 4a routine made generic. Nothing is submitted yet.
 * (gpu9 log: bank 0 enabled, slot 3 = SID 0 -> bank 0, SQE loaded.)
 *
 * Level 10 (patch 0172): the CP. Linux a8xx hw_init's required part (aperture clear, GBIF and
 * RBBM GBIF halt clear, SECVID TSB off, CP_APRIV_CNTL_PIPE per pipe through
 * CP_APERTURE_CNTL_HOST, SQE and ring base, CP_RB_CNTL 0x20c, read-pointer copies for BR and
 * BV, CP_SQE_CNTL 1) under OOB GPU_SET, then a8xx_cp_init's CP_THREAD_CONTROL + CP_ME_INIT
 * (power-up list pointer at a zeroed page), the write pointer written as Linux's fenced write
 * (GMU_AHB_FENCE_STATUS bit 0 = dropped), idle wait; then one CP_MEM_WRITE while still secure
 * to see whether it lands. Values: Linux a8xx_gpu.c / a6xx.xml A8XX and Qualcomm gen8_reg.h.
 * (gpu10 log: CP_ME_INIT consumed, CP idle; CP_MEM_WRITE wrote 0xc0ffee00 even while secure.)
 *
 * Level 11 (patch 0173): leaving secure mode as a8xx hw_init does after cp_init: the zap shader
 * gen80200_zap.mbn as PAS image 13 (a6xx_zap_shader_init) into the phone DT's
 * gpu_microcode_region (0x9959a000, 8 KiB) through pandora_adsp.c's loader (metadata in
 * ordinary contiguous memory, no SHM bridge of our own), then CP_SET_SECURE_MODE 0 in the
 * ring and a second CP_MEM_WRITE.
 * (gpu11 log: init_image, mem_setup, auth_and_reset all 0; secure mode off; 0x5ec0ff00 written.)
 *
 * Level 12 (patch 0174): commands from a separate buffer as Mesa submits them: a page mapped at
 * GPU address 0x400000 holding one CP_MEM_WRITE, called from the ring with CP_INDIRECT_BUFFER;
 * then the BR and BV copies of CP_IB1_BASE / REM_SIZE / INIT_SIZE.
 * (gpu12 log: IB ran on BR, BR IB1 base 0x400000 rem 0 init 4; BV IB1 all 0.)
 *
 * Level 13 (patch 0175): what the user interface will stand on. A contiguous buffer pool (1 GiB
 * asked, halved to 16 MiB on refusal), GPU mappings added to the live context afterwards (the
 * GPU context's table pool is now 4 MiB), and two submissions framed as Linux a7xx_submit and
 * NativeAdrenoRing do (context entry with SRAM init on the first, A8XX registers from gen8_reg.h)
 * with IBs in a pool buffer at 0x20000000, the first IB on BR, the second on BOTH; completion by
 * the ring timestamp in msm_rbmemptrs layout at scratch + 0x100.
 * (gpu13 log: both fences reached, both words written; but the pool, asked for at level 13's
 * turn while userland ran, got only 128 MiB: 1024/512/256 found no free run.)
 * Patch 0176: the pool is reserved in pandora_gpu_init, before launchd, as the myron driver
 * reserves it at start (1 GiB there on the same phone).
 *
 * Level 14 (patch 0177): the interface NativeAdreno's user client (and so Turnip's Darwin
 * backend) needs, in pandora_gpu_* functions: buffers from the pool (best-fit extents),
 * mappings at client-chosen addresses inside per-client windows, CPU views by token, framed
 * submissions of up to 16 IBs, fence waits, the always-on counter. The IOKit side is
 * iokit/Kernel/arm/PandoraAdrenoGpu.cpp. Level 14 holds OOB GPU_SET for good and runs one
 * kernel self-test through these functions. Level 13's test buffer moved to 0x1f000000.
 * (gpu14 / pgpu1 logs: 1 GiB pool before launchd; tools/pgputest PASS from user space, but every
 * CPU view logged IOKit's "IOMemoryDescriptor physical with managed page".)
 * Patch 0178: the pool comes from RAM the loader keeps from XNU when the ADT has
 * pandora-gpu-pool (mkadt_pandora.py --gpu-pool, boot_ios.sh GPUPOOL=MiB); the kernel-memory pool
 * stays as the fallback. (pgpu2 log: mapping the carved 1 GiB at once panicked in io_map.)
 * Patch 0179: the kernel maps carved-pool windows write-combined only while it touches them.
 * (pgpu3 log: unmapping an ml_io_map_wcomb window panicked, those entries are permanent.)
 * Patch 0180: the windows come from ml_io_map_unmappable, which ml_io_unmap can take back.
 * (pgpu4 log: carved 1 GiB pool, self-test and 8 pgputest runs pass, no IOKit warnings.)
 *
 * Level 15 (patch 0181): the rest of Linux a8xx hw_init (GMEM range, UCHE trap, UBWC, the A840
 * non-context registers, CP protection, interrupt and fault masks, GMEM_PROTECT), run inside
 * level 14 before the user interface opens, then read back.
 * (gpu15 log: all read back as written except RB_CMP_NC_MODE_CNTL bits 1-2; tests pass.)
 * Patch 0182: the chip id given to user space carries the enabled slice count (0x44050a31).
 * Patch 0183: gpu_step no longer waits 3.5 s for the log flush unless pandora_gpu_slow=1.
 * Patch 0187: imported buffers (BoImport, an IOSurface's pages): mapped page by page with one TLB
 * invalidate, cleaned and invalidated from the CPU caches before each submission of their client.
 * (mtl2 log: Metal renders into an IOSurface, read back by the CPU, 10/10. bb1 log: backboardd as
 * a Metal client keeps its device, but the frame dumped at 130 s is black.)
 * Patch 0189: per-client counts and a watch log of them, the ring and SMMU faults (gpu_watch).
 *
 * Addresses: mainline gcc-kaanapali.c / gpucc-kaanapali.c and the phone's device tree
 * (SM8850, "canoe"); GMU registers as in Linux a6xx/a8xx (GPU base + dword offset * 4).
 * The gating order follows UniXNU's sheng GpuPowerBoard.h (BSD-2-Clause-Patent); no code
 * is copied from it.
 */
/* Ported to Xiaomi 17 (pudding, SM8850, iPadOS 17.7.11 21H461) from data-a-live pandora_gpu.c. */
#include <sys/param.h>
#include <sys/systm.h>
#include <stdarg.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <kern/sched_prim.h>
#include <pexpert/pexpert.h>
#include <vm/pmap.h>
#include <vm/vm_kern.h>
#include <vm/vm_kern_xnu.h>     /* wuji: xnu-12377 declares kmem_alloc_contig and KMA_* here */
#include <arm/caches_internal.h>
#include <kern/kalloc.h>
#include <kern/locks.h>
#include <sys/proc.h>
#include <pexpert/device_tree.h>
extern vm_offset_t ml_io_map_wcomb(vm_offset_t, vm_size_t);
extern void ml_io_unmap(vm_offset_t, vm_size_t);
extern vm_offset_t ml_io_map_unmappable(vm_offset_t, vm_size_t, uint32_t);
#include "ArmSmmu4KStreams.h"   /* the catalog kit, kits/ArmSmmu4K (83969cd) */
#include "ArmSmmu4KProgram.h"
#include "ArmSmmu4KMmio.h"
#include "WujiGpuPerf.h"        /* the GPU interrupt's attach (armcpu_spi_attach) */
#include "wuji_gpu_fw.h"   /* generated by build-wuji-legacy-display-27.py from the tablet's own /vendor/firmware/gen80200_* */

extern kern_return_t thread_terminate(thread_t);
extern ppnum_t pmap_find_phys(pmap_t pmap, addr64_t va);
extern boolean_t pmap_is_modified(ppnum_t pn);
extern void pmap_clear_modify(ppnum_t pn);
extern vm_offset_t ml_io_map(vm_offset_t, vm_size_t);
extern void pudding_fbcon_mark(const char *);
void pandora_gpu_init(void);
void pudding_gpu_init(void);
/* wuji: printf with the format in __DATA_CONST (as WujiLog.h's WUJI_LOG): the kernel's __TEXT hole is full. */
#define GPU_LOG(format, ...) do { \
	static const char gpu_log_format[] __attribute__((section("__DATA_CONST,__const"))) = format; \
	printf(gpu_log_format, ##__VA_ARGS__); \
} while (0)

static void
pg_printf(const char *fmt, ...)
{
	char buf[320];
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (n > 0) {
		pudding_fbcon_mark(buf);
	}
}
#define printf(...) pg_printf(__VA_ARGS__)

/* Serialized SM8850 TrustZone SIP SMC helper (with QCOM_SCM_INTERRUPTED + WAITQ_SLEEP handling). */
struct pg_scm_res {
	uint64_t a0, a1, a2, a3;
};

#define PG_SCM_FN(svc, cmd)  ((1ULL << 30) | (2ULL << 24) | (((uint64_t)(svc) & 0xff) << 8) | ((cmd) & 0xff))
#define PG_SCM_ARGS(n)       ((uint64_t)(n) & 0xf)
#define PG_SCM_RW            2u
#define PG_SCM_WAITQ_SLEEP   2u
#define PG_SCM_SVC_WAITQ     0x24u
#define PG_SCM_WAITQ_RESUME  0x02u
#define PG_SCM_WAITQ_GET_CTX 0x03u
#define PG_SCM_WAKE_ONE      1u

LCK_GRP_DECLARE(pg_scm_grp, "pudding_gpu_scm");
LCK_MTX_DECLARE(pg_scm_lock, &pg_scm_grp);

static void
pg_scm_smc_raw(uint64_t fn, uint64_t arginfo, uint64_t x2, uint64_t x3, uint64_t x4, uint64_t x5,
    struct pg_scm_res *res)
{
	uint64_t a0 = fn, a6 = 0;
	for (;;) {
		register uint64_t r0 __asm__("x0") = a0;
		register uint64_t r1 __asm__("x1") = arginfo;
		register uint64_t r2 __asm__("x2") = x2;
		register uint64_t r3 __asm__("x3") = x3;
		register uint64_t r4 __asm__("x4") = x4;
		register uint64_t r5 __asm__("x5") = x5;
		register uint64_t r6 __asm__("x6") = a6;
		register uint64_t r7 __asm__("x7") = 0;
		__asm__ volatile ("smc #0"
		    : "+r"(r0), "+r"(r1), "+r"(r2), "+r"(r3), "+r"(r4), "+r"(r5), "+r"(r6), "+r"(r7)
		    :
		    : "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
		res->a0 = r0;
		res->a1 = r1;
		res->a2 = r2;
		res->a3 = r3;
		if (r0 != 1) {
			return;
		}
		a0 = 1;
		a6 = r6;
	}
}

static void
pg_scm_smc(uint64_t fn, uint64_t arginfo, uint64_t x2, uint64_t x3, uint64_t x4, uint64_t x5,
    struct pg_scm_res *res)
{
	lck_mtx_lock(&pg_scm_lock);
	pg_scm_smc_raw(fn, arginfo, x2, x3, x4, x5, res);
	for (unsigned n = 0; res->a0 == PG_SCM_WAITQ_SLEEP && n < 16; n++) {
		uint64_t call = res->a2;
		struct pg_scm_res w = {0, 0, 0, 0};
		for (unsigned ms = 0; ms < 5000; ms++) {
			pg_scm_smc_raw(PG_SCM_FN(PG_SCM_SVC_WAITQ, PG_SCM_WAITQ_GET_CTX), PG_SCM_ARGS(0), 0, 0, 0, 0, &w);
			if (w.a0 == 0 && w.a2 == PG_SCM_WAKE_ONE) {
				break;
			}
			delay(1000);
		}
		pg_scm_smc_raw(PG_SCM_FN(PG_SCM_SVC_WAITQ, PG_SCM_WAITQ_RESUME), PG_SCM_ARGS(1), call, 0, 0, 0, res);
	}
	lck_mtx_unlock(&pg_scm_lock);
}

static void
pandora_scm_call(uint64_t fn, uint64_t arginfo, uint64_t x2, uint64_t x3, uint64_t *a0, uint64_t *a1)
{
	struct pg_scm_res r;
	pg_scm_smc(fn, arginfo, x2, x3, 0, 0, &r);
	*a0 = r.a0;
	*a1 = r.a1;
}

static void
sweet_gic_counts(uint64_t *fired, uint64_t *unregistered, uint64_t *hard_disables)
{
	if (fired) *fired = 0;
	if (unregistered) *unregistered = 0;
	if (hard_disables) *hard_disables = 0;
}

#define SCM_FN(svc, cmd)  ((1ULL << 30) | (2ULL << 24) | (((uint64_t)(svc) & 0xff) << 8) | ((cmd) & 0xff))
#define SCM_ARGS(n)       ((uint64_t)(n) & 0xf)
#define SCM_SVC_GPU       0x28u
#define SCM_GPU_INIT_REGS 0x01u
#define GPU_ALWAYS_EN_REQ (1u << 0)
#define GPU_TSENSE_EN_REQ (1u << 3)
#define GPU_BCL_EN_REQ    (1u << 1)     /* qcom_scm.h QCOM_SCM_GPU_BCL_EN_REQ, KGSL kgsl_util.h */
#define GPU_CLX_EN_REQ    (1u << 2)     /* qcom_scm.h QCOM_SCM_GPU_CLX_EN_REQ (gpufix: was bit 1, the BCL bit) */

#define GCC_PA            0x00100000u
#define GCC_GPU_CFG_AHB   0x71004u     /* gcc_gpu_cfg_ahb_clk CBCR */
#define GCC_GEMNOC_GFX    0x71010u     /* gcc_gpu_gemnoc_gfx_clk CBCR */
#define GCC_GPLL0_VOTE    0x52000u     /* APCS PLL vote; bits 15/16: GPU votes */

#define GPUCC_PA          0x03d90000u
#define GPUCC_SIZE        0x9800u
#define GPUCC_PLL0        0x0000u
#define GPUCC_SMMU_VOTE   0x7000u      /* gpu_cc_..._smmu vote clock CBCR */
#define GPUCC_CX_GDSCR    0x9080u
#define GPUCC_CX_GDS_HW   0x9094u
#define GPUCC_AHB         0x90bcu
#define GPUCC_CX_GMU      0x90d4u
#define GPUCC_CXO         0x90e4u
#define GPUCC_HUB_CX_INT  0x90e8u
#define GPUCC_GMU_RCG     0x9318u
#define GPUCC_HUB_RCG     0x93f0u
#define GPUCC_SCAN_FIRST  0x9000u
#define GPUCC_SCAN_END    0x95ecu      /* regmap max_register 0x95e8 */

#define SMMU_PA           0x03da0000u  /* GR0 page */
#define SMMU_SIZE         0x40000u     /* DT kgsl-smmu reg length: 32 global + 32 context pages */
#define SMMU_SCR0         0x000u
#define SMMU_ID0          0x020u
#define SMMU_ID1          0x024u
#define SMMU_ID2          0x028u
#define SMMU_SGFSR        0x048u
#define SMMU_SMR(n)       (0x800u + 4u * (n))
#define SMMU_S2CR(n)      (0xc00u + 4u * (n))

#define GPU_PA            0x03d00000u
#define GMU_PA            0x03d37000u  /* phone DT: gmu reg, 0x68000 */
#define GMU_SIZE          0x68000u
#define GMU_REG(dw)       (GPU_PA + 4u * (dw) - GMU_PA)

#define CMDDB_PA          0x81c60000u
#define CMDDB_SIZE        0x20000u

#define CBCR_CLK_OFF      (1u << 31)
#define CBCR_CLK_ENABLE   (1u << 0)
#define GDSCR_PWR_ON      (1u << 31)

static int gpu_chan;
static bool gpu_ready;

static void
gpu_sleep(unsigned ms)
{
	uint64_t deadline;
	clock_interval_to_deadline(ms, NSEC_PER_MSEC, &deadline);
	(void)assert_wait_deadline(&gpu_chan, THREAD_UNINT, deadline);
	thread_block(THREAD_CONTINUE_NULL);
}

static uint32_t
gpu_rd(vm_offset_t b, uint32_t o)
{
	uint32_t v = *(volatile uint32_t *)(b + o);
	__asm__ volatile ("dmb oshld" ::: "memory");
	return v;
}

/* Log what comes next; with boot-arg pandora_gpu_slow=1 also let the log thread write it before
 * the step runs (the bring-up default until patch 0183: 27 steps x 3.5 s held the user
 * interface back by over a minute once the bring-up stopped hanging). */
static void
gpu_step(const char *what)
{
	static int slow = -1;
	if (slow < 0) {
		slow = 0;
		(void)PE_parse_boot_argn("pandora_gpu_slow", &slow, sizeof(slow));
	}
	printf("[PUGPU]: next: %s\n", what);
	if (slow) {
		gpu_sleep(3500);
	}
}

/* ---- cmd-db (same layout as pandora_adsp.c) ------------------------------------------- */

static vm_offset_t gpu_db;

static uint16_t
db16(uint32_t off)
{
	return (uint16_t)(gpu_rd(gpu_db, off & ~3u) >> (8u * (off & 3u)));
}

static int
cmddb_find(const char *res, uint32_t *addr, uint32_t *aux, uint32_t *auxlen)
{
	uint32_t key[2] = {0, 0};
	for (unsigned i = 0; i < 8 && res[i]; i++) {
		key[i / 4] |= (uint32_t)(uint8_t)res[i] << (8u * (i % 4));
	}
	for (unsigned i = 0; i < 8; i++) {
		uint32_t h = 8u + 16u * i;
		if (!db16(h)) {
			break;
		}
		uint32_t entries = 144 + db16(h + 2), data = 144 + db16(h + 4);
		unsigned count = db16(h + 6);
		for (unsigned j = 0; j < count && entries + 24 * (j + 1) <= CMDDB_SIZE; j++) {
			uint32_t e = entries + 24 * j;
			if (gpu_rd(gpu_db, e) == key[0] && gpu_rd(gpu_db, e + 4) == key[1]) {
				*addr = gpu_rd(gpu_db, e + 16);
				*auxlen = db16(e + 20);
				*aux = data + db16(e + 22);
				return 0;
			}
		}
	}
	return ENOENT;
}

static void
gpu_cmddb(void)
{
	static const char *const res[] = {
		"gfx.lvl", "mx.lvl", "cx.lvl", "gmxc.lvl", "mxc.lvl", "SH0", "MC0", "ACV", "CN0",
	};
	gpu_db = ml_io_map(CMDDB_PA, CMDDB_SIZE);
	if (!gpu_db) {
		printf("[PUGPU]: cmd-db not mapped\n");
		return;
	}
	for (unsigned i = 0; i < sizeof(res) / sizeof(res[0]); i++) {
		uint32_t addr, aux, auxlen;
		if (cmddb_find(res[i], &addr, &aux, &auxlen)) {
			printf("[PUGPU]: cmd-db %s: not found\n", res[i]);
			continue;
		}
		char line[160];
		int n = snprintf(line, sizeof(line), "[PUGPU]: cmd-db %s: addr %#x aux %u:", res[i],
		    addr, auxlen);
		for (uint32_t k = 0; k + 2 <= auxlen && k < 32 && n > 0 && (size_t)n < sizeof(line) - 6; k += 2) {
			n += snprintf(line + n, sizeof(line) - (size_t)n, " %x", db16(aux + k));
		}
		printf("%s\n", line);
	}
}

/* ---- level 1 ---------------------------------------------------------------------------- */

static void
gpu_dump(vm_offset_t b, uint32_t first, uint32_t end, const char *name)
{
	for (uint32_t o = first; o < end; o += 32) {
		uint32_t v[8] = {0};
		bool any = false;
		for (unsigned k = 0; k < 8 && o + 4 * k < end; k++) {
			v[k] = gpu_rd(b, o + 4 * k);
			any |= v[k] != 0;
		}
		if (any) {
			printf("[PUGPU]: %s %04x: %08x %08x %08x %08x %08x %08x %08x %08x\n", name, o,
			    v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
		}
	}
}

static void
gpu_wr(vm_offset_t b, uint32_t o, uint32_t v)
{
	__asm__ volatile ("dmb oshst" ::: "memory");
	*(volatile uint32_t *)(b + o) = v;
	__asm__ volatile ("dsb osh" ::: "memory");
}

/* Poll until (reg & mask) == want, at most us microseconds; returns the last value read. */
static uint32_t
gpu_poll(vm_offset_t b, uint32_t o, uint32_t mask, uint32_t want, unsigned us, bool *ok)
{
	uint32_t v = gpu_rd(b, o);
	for (unsigned t = 0; (v & mask) != want && t < us; t += 10) {
		delay(10);
		v = gpu_rd(b, o);
	}
	*ok = (v & mask) == want;
	return v;
}

static vm_offset_t gpu_cc, gpu_gcc71, gpu_gcc52, gpu_smmu_va, gpu_gmu, gpu_regs;

/* GCC (always on), then GPUCC if gcc_gpu_cfg_ahb is enabled. False: GPUCC not readable. */
static bool
gpu_read_cc(bool full)
{
	if (!gpu_gcc71) gpu_gcc71 = ml_io_map(GCC_PA + GCC_GPU_CFG_AHB - 0x4u, 0x1000);
	if (!gpu_gcc52) gpu_gcc52 = ml_io_map(GCC_PA + GCC_GPLL0_VOTE, 0x1000);
	vm_offset_t gcc71 = gpu_gcc71, gcc52 = gpu_gcc52;
	if (!gcc71 || !gcc52) {
		printf("[PUGPU]: GCC not mapped\n");
		return false;
	}
	uint32_t cfg_ahb = gpu_rd(gcc71, 4), gemnoc = gpu_rd(gcc71, GCC_GEMNOC_GFX - GCC_GPU_CFG_AHB + 4);
	uint32_t gpll0 = gpu_rd(gcc52, 0);
	printf("[PUGPU]: GCC gpu_cfg_ahb %08x gemnoc_gfx %08x gpll0_vote %08x (gpu bits %u%u)\n",
	    cfg_ahb, gemnoc, gpll0, (gpll0 >> 16) & 1, (gpll0 >> 15) & 1);
	if (!(cfg_ahb & CBCR_CLK_ENABLE)) {
		printf("[PUGPU]: gpu_cfg_ahb not enabled: GPUCC not read\n");
		return false;
	}
	if (!gpu_cc) {
		gpu_step("GPUCC");
		gpu_cc = ml_io_map(GPUCC_PA, GPUCC_SIZE);
		if (!gpu_cc) {
			printf("[PUGPU]: GPUCC not mapped\n");
			return false;
		}
	}
	vm_offset_t cc = gpu_cc;
	printf("[PUGPU]: GPUCC cx_gdscr %08x hw %08x ahb %08x cx_gmu %08x cxo %08x hub_cx_int %08x "
	    "smmu_vote %08x\n", gpu_rd(cc, GPUCC_CX_GDSCR), gpu_rd(cc, GPUCC_CX_GDS_HW), gpu_rd(cc, GPUCC_AHB),
	    gpu_rd(cc, GPUCC_CX_GMU), gpu_rd(cc, GPUCC_CXO), gpu_rd(cc, GPUCC_HUB_CX_INT),
	    gpu_rd(cc, GPUCC_SMMU_VOTE));
	printf("[PUGPU]: GPUCC gmu_rcg %08x %08x hub_rcg %08x %08x\n", gpu_rd(cc, GPUCC_GMU_RCG),
	    gpu_rd(cc, GPUCC_GMU_RCG + 4), gpu_rd(cc, GPUCC_HUB_RCG), gpu_rd(cc, GPUCC_HUB_RCG + 4));
	int verbose = 0;
	(void)PE_parse_boot_argn("pudding_gpu_verbose", &verbose, sizeof(verbose));
	if (full && verbose) {
		gpu_dump(cc, GPUCC_PLL0, GPUCC_PLL0 + 0x40, "GPUCC pll0");
		gpu_dump(cc, GPUCC_SMMU_VOTE, GPUCC_SMMU_VOTE + 0x100, "GPUCC");
		gpu_dump(cc, GPUCC_SCAN_FIRST, GPUCC_SCAN_END, "GPUCC");
	}
	return true;
}

static bool
gpu_cx_on(void)
{
	return gpu_rd(gpu_cc, GPUCC_CX_GDSCR) & GDSCR_PWR_ON;
}

/* GPU SMMU, GR0 page, one stream-match entry at a time; only with CX on and its clock running. */
static void
gpu_read_smmu(void)
{
	uint32_t smmu_vote = gpu_rd(gpu_cc, GPUCC_SMMU_VOTE);
	bool cx_on = gpu_cx_on();
	if (!cx_on || (smmu_vote & CBCR_CLK_OFF)) {
		printf("[PUGPU]: CX %s, SMMU vote clock %s: SMMU not read\n", cx_on ? "on" : "off",
		    (smmu_vote & CBCR_CLK_OFF) ? "off" : "on");
		return;
	}
	gpu_step("GPU SMMU GR0 ID registers");
	if (!gpu_smmu_va) gpu_smmu_va = ml_io_map(SMMU_PA, SMMU_SIZE);
	vm_offset_t smmu = gpu_smmu_va;
	if (!smmu) {
		printf("[PUGPU]: SMMU not mapped\n");
		return;
	}
	uint32_t id0 = gpu_rd(smmu, SMMU_ID0);
	printf("[PUGPU]: SMMU sCR0 %08x ID0 %08x ID1 %08x ID2 %08x sGFSR %08x\n",
	    gpu_rd(smmu, SMMU_SCR0), id0, gpu_rd(smmu, SMMU_ID1), gpu_rd(smmu, SMMU_ID2),
	    gpu_rd(smmu, SMMU_SGFSR));
	unsigned nsmr = MIN(id0 & 0xffu, 128u), valid = 0;
	for (unsigned i = 0; i < nsmr; i++) {
		if (i % 16 == 0) {
			char what[48];
			snprintf(what, sizeof(what), "SMMU SMR/S2CR %u..%u of %u", i, MIN(i + 15, nsmr - 1), nsmr);
			gpu_step(what);
		}
		uint32_t smr = gpu_rd(smmu, SMMU_SMR(i));
		uint32_t s2cr = gpu_rd(smmu, SMMU_S2CR(i));
		if (smr & (1u << 31)) {
			valid++;
			printf("[PUGPU]: SMMU SMR[%u] %08x (id %#x mask %#x) S2CR %08x\n", i, smr,
			    smr & 0xffffu, (smr >> 16) & 0x7fffu, s2cr);
		}
	}
	printf("[PUGPU]: SMMU %u of %u stream-match entries valid\n", valid, nsmr);
}

/* GMU state; only with CX on and gpu_cc_ahb and cx_gmu running. */
static void
gpu_read_gmu(void)
{
	uint32_t ahb = gpu_rd(gpu_cc, GPUCC_AHB), cx_gmu = gpu_rd(gpu_cc, GPUCC_CX_GMU);
	bool cx_on = gpu_cx_on();
	if (!cx_on || (ahb & CBCR_CLK_OFF) || (cx_gmu & CBCR_CLK_OFF)) {
		printf("[PUGPU]: CX %s, gpu_cc_ahb %s, cx_gmu %s: GMU not read\n", cx_on ? "on" : "off",
		    (ahb & CBCR_CLK_OFF) ? "off" : "on", (cx_gmu & CBCR_CLK_OFF) ? "off" : "on");
		return;
	}
	gpu_step("GMU state registers");
	if (!gpu_gmu) gpu_gmu = ml_io_map(GMU_PA, GMU_SIZE);
	vm_offset_t gmu = gpu_gmu;
	if (!gmu) {
		printf("[PUGPU]: GMU window not mapped\n");
		return;
	}
	printf("[PUGPU]: GMU cm3_sysreset %08x fw_init_result %08x hfi_ctrl_status %08x "
	    "gfx_pwr_clk_status %08x rpmh_power_state %08x ao_host_irq %08x\n",
	    gpu_rd(gmu, GMU_REG(0x1f800)), gpu_rd(gmu, GMU_REG(0x1f81c)), gpu_rd(gmu, GMU_REG(0x1f980)),
	    gpu_rd(gmu, GMU_REG(0x1f7e8)), gpu_rd(gmu, GMU_REG(0x1f7e9)), gpu_rd(gmu, GMU_REG(0x23b05)));
	printf("[PUGPU]: RSCC status %08x CX_MISC tcm_ret %08x\n",
	    gpu_rd(gmu, 0x03d50000u + 0x101u * 4 - GMU_PA), gpu_rd(gmu, 0x03d9e000u + 0x39u * 4 - GMU_PA));
}

/* Enable a branch clock (CBCR bit 0) and wait for CLK_OFF to clear. */
static bool
gpu_branch_on(uint32_t cbcr, const char *name)
{
	bool ok;
	uint32_t v = gpu_rd(gpu_cc, cbcr);
	if (!(v & CBCR_CLK_OFF)) {
		printf("[PUGPU]: %s already running (%08x)\n", name, v);
		return true;
	}
	gpu_wr(gpu_cc, cbcr, v | CBCR_CLK_ENABLE);
	v = gpu_poll(gpu_cc, cbcr, CBCR_CLK_OFF, 0, 500, &ok);
	printf("[PUGPU]: %s on: %08x %s\n", name, v, ok ? "running" : "STILL OFF");
	return ok;
}

/* Level 2: CX GDSC on (gdsc.c: clear SW_COLLAPSE, poll PWR_ON in gds_hw_ctrl), clocks on. */
static bool
gpu_level2(void)
{
	bool ok;
	uint32_t g = gpu_rd(gpu_cc, GPUCC_CX_GDSCR);
	if (g & GDSCR_PWR_ON) {
		printf("[PUGPU]: CX GDSC already on (%08x)\n", g);
	} else {
		gpu_step("CX GDSC on (clear SW_COLLAPSE)");
		gpu_wr(gpu_cc, GPUCC_CX_GDSCR, g & ~1u);
		uint32_t hw = gpu_poll(gpu_cc, GPUCC_CX_GDS_HW, GDSCR_PWR_ON, GDSCR_PWR_ON, 1000, &ok);
		printf("[PUGPU]: CX GDSC: gdscr %08x hw %08x %s\n", gpu_rd(gpu_cc, GPUCC_CX_GDSCR), hw,
		    ok ? "on" : "DID NOT TURN ON");
		if (!ok) {
			return false;
		}
	}
	gpu_step("gpu_cc clocks (cxo, hub, gmu, ahb, smmu_vote) on");
	/* gpucc-kaanapali.c gpu_cc_kaanapali_critical_cbcrs: the GMU's RSC, which takes the GX rail down and up in IFPC, runs on these. */
	printf("[PUGPU]: GPUCC always-on clocks before: rscc_xo %08x cxo %08x rscc_hub %08x hub %08x\n", gpu_rd(gpu_cc, 0x9004),
	    gpu_rd(gpu_cc, 0x9008), gpu_rd(gpu_cc, 0x93e8), gpu_rd(gpu_cc, 0x93ec));
	gpu_wr(gpu_cc, 0x9008, gpu_rd(gpu_cc, 0x9008) | CBCR_CLK_ENABLE);
	gpu_wr(gpu_cc, 0x93e8, gpu_rd(gpu_cc, 0x93e8) | CBCR_CLK_ENABLE);
	gpu_wr(gpu_cc, 0x9004, gpu_rd(gpu_cc, 0x9004) | CBCR_CLK_ENABLE);
	(void)gpu_branch_on(GPUCC_CXO, "gpu_cc_cxo");
	(void)gpu_branch_on(GPUCC_HUB_CX_INT, "gpu_cc_hub_cx_int");
	(void)gpu_branch_on(GPUCC_CX_GMU, "gpu_cc_cx_gmu");
	bool a = gpu_branch_on(GPUCC_AHB, "gpu_cc_ahb");
	bool s = gpu_branch_on(GPUCC_SMMU_VOTE, "SMMU vote clock");
	return a && s;
}

/*
 * wuji: gpu_cc_pll0 as Linux gpucc-kaanapali.c configures it (Taycan EKO_T = clk_lucid_evo_pll_configure, 950 MHz:
 * L 0x31, CAL_L 0x48, alpha 0x7aaa, config_ctl 25c400e7/0a8062e0/f51dea20, user_ctl 0x408 (post-div /2), user_ctl_u 2)
 * and enables it (alpha_pll_lucid_evo_enable), so gpu_cc_gmu_clk_src can run the GMU at 475 MHz from PLL0_OUT_EVEN with
 * hardware control (hw_clk_ctrl, CFG bit 20) as upstream does; qcom,gmu-freq-table 475/575/700/750 MHz all come from PLL0
 * and the perf table's CX levels tell the GMU so. pudding's 200 MHz from GPLL0 left PLL0 unconfigured and HW control off;
 * every boot that put GX at NOM or above later reset hard (apfs-71..83).
 */
static bool
gpu_pll0_on(void)
{
	vm_offset_t cc = gpu_cc;
	const uint32_t mode = gpu_rd(cc, 0x0), opmode = gpu_rd(cc, 0x4);
	if ((mode & 1u) && (opmode & 1u)) {     /* trion_pll_is_enabled: OUTCTRL and RUN */
		printf("[PUGPU]: PLL0 already running (mode %08x l %08x user %08x)\n", mode, gpu_rd(cc, 0x10), gpu_rd(cc, 0x18));
		return true;
	}
	static const struct { uint32_t off, val; } cfg[] = {
		{ 0x10, 0x31u | (0x48u << 16) }, { 0x14, 0x7aaa }, { 0x20, 0x25c400e7 }, { 0x24, 0x0a8062e0 },
		{ 0x28, 0xf51dea20 }, { 0x18, 0x00000408 }, { 0x1c, 0x00000002 },
	};
	for (unsigned i = 0; i < sizeof(cfg) / sizeof(cfg[0]); i++) {
		gpu_wr(cc, cfg[i].off, cfg[i].val);
	}
	gpu_wr(cc, 0x0, gpu_rd(cc, 0x0) & ~1u);         /* output off */
	gpu_wr(cc, 0x4, 0);                             /* STANDBY */
	gpu_wr(cc, 0x0, gpu_rd(cc, 0x0) | (1u << 2));   /* RESET_N */
	/* alpha_pll_lucid_evo_enable */
	gpu_wr(cc, 0x0, gpu_rd(cc, 0x0) | (1u << 2));
	gpu_wr(cc, 0x4, 1);                             /* RUN */
	unsigned us = 0;
	while (!(gpu_rd(cc, 0x0) & (1u << 31)) && us < 1500) {
		delay(1);
		us++;
	}
	if (!(gpu_rd(cc, 0x0) & (1u << 31))) {
		printf("[PUGPU]: PLL0 did not lock (mode %08x opmode %08x)\n", gpu_rd(cc, 0x0), gpu_rd(cc, 0x4));
		return false;
	}
	gpu_wr(cc, 0x18, gpu_rd(cc, 0x18) | 7u);        /* PLL_OUT_MASK */
	gpu_wr(cc, 0x0, gpu_rd(cc, 0x0) | 1u);          /* OUTCTRL */
	__asm__ volatile ("dsb sy" ::: "memory");
	printf("[PUGPU]: PLL0 950 MHz locked in %u us (mode %08x l %08x user %08x); GMU clock 475 MHz from PLL0 even\n", us,
	    gpu_rd(cc, 0x0), gpu_rd(cc, 0x10), gpu_rd(cc, 0x18));
	return true;
}

/* Level 3: GPLL0 votes for the GPU, then SCM GPU_INIT_REGS. */
static bool
gpu_set_rcg(uint32_t cmd_off, uint32_t cfg_val)
{
	bool ok = false;
	gpu_wr(gpu_cc, cmd_off + 4u, cfg_val);
	gpu_wr(gpu_cc, cmd_off, gpu_rd(gpu_cc, cmd_off) | 1u);
	(void)gpu_poll(gpu_cc, cmd_off, 1u, 0u, 1000u, &ok);
	return ok;
}

static bool gpu_tz_regs_ok;

/*
 * KGSL gen8_enable_ahb_timeout_detection, right after the clocks and GPU_INIT_REGS as gen8_gmu_first_boot: a CX AHB access
 * that stalls longer than 2^18 hub cycles (1.75 ms at 150 MHz, under gen8_2_0 noc_timeout_us 3410) ends as an error response
 * instead of a NoC timeout that resets the board. ADRENO_AHB_CNTL_DEFAULT | 18 = 0x1b12; GEN8_GPU_CX_MISC_CX_AHB_*_CNTL
 * 0x27810..0x27814 (AON, GMU, CP, VBIF_SMMU, HOST). wuji-gpu-ahb=0: off.
 */
static void
gpu_ahb_timeout(void)
{
	uint32_t on = 1;
	(void)PE_parse_boot_argn("wuji-gpu-ahb", &on, sizeof(on));
	if (!gpu_gmu) gpu_gmu = ml_io_map(GMU_PA, GMU_SIZE);
	if (!on || !gpu_gmu) {
		printf("[PUGPU]: AHB timeout off\n");
		return;
	}
	for (uint32_t i = 0; i < 5; i++) {
		gpu_wr(gpu_gmu, 0x03d9e040u + 4u * i - GMU_PA, 0x1b12u);
	}
	printf("[PUGPU]: AHB timeout %08x x5 (aon %08x host %08x)\n", 0x1b12u, gpu_rd(gpu_gmu, 0x03d9e040u - GMU_PA),
	    gpu_rd(gpu_gmu, 0x03d9e050u - GMU_PA));
}

static bool
gpu_level3(void)
{
	if (!gpu_gcc52) gpu_gcc52 = ml_io_map(GCC_PA + GCC_GPLL0_VOTE, 0x1000);
	vm_offset_t gcc52 = gpu_gcc52;
	if (!gcc52) {
		printf("[PUGPU]: GCC not mapped\n");
		return false;
	}
	gpu_step("GPLL0 votes + GMU(200MHz)/HUB(150MHz) RCGs");
	uint32_t v = gpu_rd(gcc52, 0);
	gpu_wr(gcc52, 0, v | (1u << 15) | (1u << 16));
	delay(50);
	uint32_t gmu_pll = 1;
	(void)PE_parse_boot_argn("wuji-gpu-gmu-pll", &gmu_pll, sizeof(gmu_pll));
	bool gmu_rcg_ok = gmu_pll && gpu_pll0_on() ? gpu_set_rcg(GPUCC_GMU_RCG, 0x100201u) : gpu_set_rcg(GPUCC_GMU_RCG, 0x505u);
	bool hub_rcg_ok = gpu_set_rcg(GPUCC_HUB_RCG, 0x603u);
	printf("[PUGPU]: gpll0_vote %08x -> %08x gmu_rcg=%x(ok=%d) hub_rcg=%x(ok=%d)\n",
	    v, gpu_rd(gcc52, 0), gpu_rd(gpu_cc, GPUCC_GMU_RCG + 4u), gmu_rcg_ok,
	    gpu_rd(gpu_cc, GPUCC_HUB_RCG + 4u), hub_rcg_ok);

	uint64_t a0, a1;
	uint64_t id = (2ULL << 24) | (SCM_SVC_GPU << 8) | SCM_GPU_INIT_REGS;
	pandora_scm_call(SCM_FN(6, 1), SCM_ARGS(1), id, 0, &a0, &a1);
	printf("[PUGPU]: SCM is_call_avail(gpu, init_regs) -> a0 %#llx a1 %#llx\n", a0, a1);
	gpu_step("SCM GPU_INIT_REGS (ALWAYS_EN | TSENSE_EN)");
	/* KGSL gen8_scm_gpu_init_cx_regs: ALWAYS | BCL | CLX | TSENSE; the GMU features follow only if TZ took them. */
	uint32_t clx = 0, bcl = 1;   /* gpufix: CLX off by default (CLX on reset the board within ~20 level changes) */
	(void)PE_parse_boot_argn("wuji-gpu-clx", &clx, sizeof(clx));
	(void)PE_parse_boot_argn("wuji-gpu-bcl", &bcl, sizeof(bcl));
	const uint32_t req = GPU_ALWAYS_EN_REQ | GPU_TSENSE_EN_REQ | (bcl ? GPU_BCL_EN_REQ : 0) | (clx ? GPU_CLX_EN_REQ : 0);
	pandora_scm_call(SCM_FN(SCM_SVC_GPU, SCM_GPU_INIT_REGS), SCM_ARGS(1), req, 0, &a0, &a1);
	gpu_tz_regs_ok = a0 == 0;
	printf("[PUGPU]: SCM GPU_INIT_REGS(%#x) -> a0 %#llx a1 %#llx\n", req, a0, a1);
	gpu_ahb_timeout();
	return a0 == 0;
}

/* ---- level 4a: the GMU's SMMU context ------------------------------------------------- */

#define GMU_SID           5u           /* DT gmu iommus = <&kgsl_smmu 0x5 0x0> */
#define GMU_ACTLR         0x32bu       /* DT qcom,actlr for the GPU SMMU's streams */
#define GMU_BANK          1u
#define GMU_ASID          1u
#define GMU_SLOT          2u
#define GMU_TABLE_PAGES   64u
#define GPU_TABLE_PAGES   2048u     /* 8 MiB: the level-9 tables plus room for ~4 GiB of later 4K maps (0332: more clients) */
#define GPU_INPUT_BITS    36u       /* 0219: the GPU context's addresses; room for the clients' 4 GiB windows */

struct gmu_buf {
	const char *name;
	uint64_t iova, bytes;
	unsigned perm;
	vm_offset_t va;
	uint64_t pa;
};

/* Linux a6xx_gmu_init / a6xx_gmu_memory_alloc for a8xx, sorted by GMU address. */
static struct gmu_buf gmu_bufs[] = {
	{ "icache", 0x00004000u, 0xffc000u, ArmSmmu4KRead | ArmSmmu4KWrite | ArmSmmu4KExecute | ArmSmmu4KPrivileged, 0, 0 },
	{ "dummy", 0x60000000u, 0x4000u, ArmSmmu4KRead | ArmSmmu4KWrite, 0, 0 },
	{ "log", 0x60004000u, 0x4000u, ArmSmmu4KRead | ArmSmmu4KWrite, 0, 0 },
	{ "hfi", 0x60008000u, 0x4000u, ArmSmmu4KRead | ArmSmmu4KWrite, 0, 0 },
	{ "debug", 0x60400000u, 0x7000u, ArmSmmu4KRead | ArmSmmu4KWrite, 0, 0 },
};
#define GMU_NBUFS (sizeof(gmu_bufs) / sizeof(gmu_bufs[0]))

static ArmSmmu4KMmio smmu_mmio;
static ArmSmmu4KIo smmu_io;

/* One context bank with its tables and one routed stream; lives for the rest of the boot. */
struct smmu_ctx {
	ArmSmmu4KConfig tcfg;
	ArmSmmu4KResult tables;
	ArmSmmu4KContextConfig ctx;
	ArmSmmu4KProgramResult prog;
	ArmSmmu4KStreamState streams;
	ArmSmmu4KStreamResult sres;
	vm_offset_t tva;                /* table pool: kernel address, size in pages, next unused page */
	unsigned tpages, tnext;
	unsigned bank;
	uint32_t cb;                    /* the context bank's page in the SMMU window (FSR at +0x58) */
};
static struct smmu_ctx gmu_smmu, gpu_smmu;

/* Physically contiguous, zeroed, wired for good; returns the kernel address and fills *pa. */
static vm_offset_t
gpu_contig(uint64_t bytes, uint64_t *pa)
{
	vm_offset_t va = 0;
	vm_size_t alloc_bytes = round_page((vm_size_t)bytes);
	if (kmem_alloc_contig(kernel_map, &va, alloc_bytes, PAGE_MASK, 0, 0,
	    KMA_DATA | KMA_ZERO | KMA_PERMANENT, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		return 0;
	}
	*pa = ptoa_64(pmap_find_phys(kernel_pmap, (addr64_t)va));
	/* The SMMU walks the tables and the GMU reads the buffers non-cacheably. */
	clean_dcache64((addr64_t)*pa, (unsigned)alloc_bytes, TRUE);
	return va;
}


/* Allocate the buffers (physically contiguous, zeroed) and log where they are. */
static bool
gpu_alloc_bufs(const char *who, struct gmu_buf *bufs, unsigned n)
{
	for (unsigned i = 0; i < n; i++) {
		struct gmu_buf *b = &bufs[i];
		b->va = gpu_contig(b->bytes, &b->pa);
		if (!b->va) {
			printf("[PUGPU]: %s %s: no %#llx contiguous bytes\n", who, b->name, b->bytes);
			return false;
		}
		printf("[PUGPU]: %s %s: iova %#llx bytes %#llx pa %#llx\n", who, b->name, b->iova, b->bytes, b->pa);
	}
	return true;
}

/* Tables for bufs, context bank BANK (ACTLR, programmed, read back, enabled) and stream SID
 * routed to it through stream-match slot SLOT, all through ArmSmmu4K. */
static bool
smmu_ctx_up(const char *who, struct smmu_ctx *c, struct gmu_buf *bufs, unsigned n, unsigned bank,
    unsigned asid, unsigned slot, unsigned sid, unsigned tpages, unsigned want_in)
{
	uint64_t tpa;
	char step[96];   /* wuji (apfs-48: the GPU context hung before its tables were logged): checkpoints */
	snprintf(step, sizeof(step), "%s SMMU: %u table pages, physically contiguous", who, tpages);
	gpu_step(step);
	vm_offset_t tva = gpu_contig(tpages * 0x1000ull, &tpa);
	if (!tva) {
		printf("[PUGPU]: %s tables: no memory\n", who);
		return false;
	}

	/* SMMU window and what the context encoding needs from it. */
	if (!gpu_smmu_va) {
		gpu_smmu_va = ml_io_map(SMMU_PA, SMMU_SIZE);
		if (!gpu_smmu_va) {
			printf("[PUGPU]: SMMU window not mapped\n");
			return false;
		}
	}
	if (!smmu_mmio.mapping) {
		smmu_mmio.mapping = (volatile unsigned char *)gpu_smmu_va;
		smmu_mmio.bytes = SMMU_SIZE;
		if (ArmSmmu4KBindMmio(&smmu_mmio, &smmu_io) != ArmSmmu4KSuccess) {
			return false;
		}
	}
	vm_offset_t smmu = gpu_smmu_va;
	uint32_t id0 = gpu_rd(smmu, SMMU_ID0), id1 = gpu_rd(smmu, SMMU_ID1), id2 = gpu_rd(smmu, SMMU_ID2);
	static const uint8_t oas_bits[16] = {32, 36, 40, 42, 44, 48};
	unsigned oas = ((id2 >> 4) & 15) < 6 ? oas_bits[(id2 >> 4) & 15] : 0;
	if (oas > 40) {
		oas = 40;
	}

	/* Tables. */
	ArmSmmu4KRange ranges[8];
	uint64_t leaves = 0;
	if (n > 8) {
		return false;
	}
	for (unsigned i = 0; i < n; i++) {
		ranges[i] = (ArmSmmu4KRange){ bufs[i].iova, bufs[i].pa, bufs[i].bytes, bufs[i].perm, 0, 2 };
		leaves += bufs[i].bytes / 0x1000;
		if ((bufs[i].pa >> oas) != 0) {
			printf("[PUGPU]: %s %s above the %u-bit output size\n", who, bufs[i].name, oas);
			return false;
		}
	}
	/* 0219: input size WANT_IN when the upstream bus carries it (ID2.UBS: 32 36 40 42 44 49 64 bits), else 32. */
	static const uint8_t ubs_bits[16] = {32, 36, 40, 42, 44, 49, 64};
	const unsigned ubs = ((id2 >> 8) & 15) < 7 ? ubs_bits[(id2 >> 8) & 15] : 32;
	const unsigned in = want_in <= ubs ? want_in : 32;
	snprintf(step, sizeof(step), "%s SMMU: build tables at %#llx (%llu leaves)", who, tpa, leaves);
	gpu_step(step);
	c->tcfg = (ArmSmmu4KConfig){ in, oas, tpa, (size_t)leaves };
	ArmSmmu4KStatus st = ArmSmmu4KBuild(&c->tcfg, ranges, n, (uint64_t *)tva, tpages, &c->tables);
	printf("[PUGPU]: %s tables: status %d root %#llx pages %zu leaves %zu start level %u mair %#llx "
	    "(in %u, oas %u, id0 %08x id1 %08x id2 %08x)\n", who, st, c->tables.root_physical, c->tables.table_pages,
	    c->tables.leaf_pages, c->tables.start_level, c->tables.mair, in, oas, id0, id1, id2);
	if (st != ArmSmmu4KSuccess) {
		return false;
	}
	clean_dcache64((addr64_t)tpa, (unsigned)(c->tables.table_pages * 0x1000), TRUE);
	c->tva = tva;
	c->tpages = tpages;
	c->tnext = (unsigned)c->tables.table_pages;
	c->bank = bank;

	/* Context bank: must be disabled; ACTLR is the platform's part (the kit does not write it). */
	uint64_t page = (id1 & (1u << 31)) ? 0x10000 : 0x1000;
	uint64_t numpage = 1ull << (((id1 >> 28) & 7) + 1);
	uint64_t cb = numpage * page + bank * page;
	c->cb = (uint32_t)cb;
	if (cb + 0x1000 > SMMU_SIZE) {
		printf("[PUGPU]: context bank %u at %#llx outside the window\n", bank, cb);
		return false;
	}
	snprintf(step, sizeof(step), "%s SMMU: read context bank %u at %#llx", who, bank, cb);
	gpu_step(step);
	uint32_t sctlr = gpu_rd(smmu, (uint32_t)cb);
	printf("[PUGPU]: SMMU bank %u at %#llx: sctlr %08x actlr %08x cbar %08x\n", bank, cb, sctlr,
	    gpu_rd(smmu, (uint32_t)cb + 4), gpu_rd(smmu, (uint32_t)(page + 4 * bank)));
	if (sctlr & 1) {
		printf("[PUGPU]: bank %u already enabled: stop\n", bank);
		return false;
	}
	gpu_step("SMMU: ACTLR, then program and enable the context");
	gpu_wr(smmu, (uint32_t)cb + 4, GMU_ACTLR);
	/* 0316: faults terminate the faulting access only (SCTLR.HUPCF, continue_after_fault). With HUPCF 0 every
	 * later access of the context was terminated too until the fault was cleared, which the watch thread does
	 * every 5 s: the GPU could not even fetch commands and hung for good (post6, post9: a compute dispatch of the
	 * Astronomy poster read address 0). Linux's arm-smmu-qcom sets HUPCF on the Adreno SMMU's contexts for the
	 * same reason ("keep the GPU from hanging"). */
	c->ctx = (ArmSmmu4KContextConfig){ &c->tcfg, NULL, &c->tables, NULL, id0, id2, asid, 0, 0, 1, 0 };   /* 0: one TTBR0 */
	st = ArmSmmu4KProgramDisabledContext(&smmu_io, bank, &c->ctx, 1000, &c->prog);
	printf("[PUGPU]: %s SMMU context: status %d phase %u writes %u enabled %u fsr %08x actlr %08x sctlr %08x "
	    "tcr %08x ttbr0 %#llx mair0 %08x\n", who, st, c->prog.phase, c->prog.writes, c->prog.enabled,
	    c->prog.fault_status, gpu_rd(smmu, (uint32_t)cb + 4), c->prog.readback.sctlr, c->prog.readback.tcr,
	    c->prog.readback.ttbr0, c->prog.readback.mair0);
	if (st != ArmSmmu4KSuccess) {
		return false;
	}

	/* Stream: the free slot's S2CR must fault before the kit attaches it. */
	uint32_t smr = gpu_rd(smmu, SMMU_SMR(slot)), s2cr = gpu_rd(smmu, SMMU_S2CR(slot));
	printf("[PUGPU]: SMMU slot %u before: smr %08x s2cr %08x\n", slot, smr, s2cr);
	if (smr & (1u << 31)) {
		printf("[PUGPU]: slot %u in use: stop\n", slot);
		return false;
	}
	if (s2cr != (2u << 16)) {
		gpu_wr(smmu, SMMU_S2CR(slot), 2u << 16);
		printf("[PUGPU]: slot %u S2CR set to fault: %08x\n", slot, gpu_rd(smmu, SMMU_S2CR(slot)));
	}
	gpu_step("SMMU: route the stream to the context");
	ArmSmmu4KStream route = { slot, (uint16_t)sid };
	st = ArmSmmu4KAttachStreams(&smmu_io, &c->streams, &route, 1, bank, &c->ctx, &c->sres);
	printf("[PUGPU]: %s SMMU stream %u: status %d phase %u writes %u verified %u global fault %08x; "
	    "slot %u smr %08x s2cr %08x\n", who, sid, st, c->sres.phase, c->sres.writes, c->sres.streams_verified,
	    c->sres.global_fault, slot, gpu_rd(smmu, SMMU_SMR(slot)), gpu_rd(smmu, SMMU_S2CR(slot)));
	return st == ArmSmmu4KSuccess;
}

static bool
gpu_level4a(void)
{
	return gpu_alloc_bufs("GMU", gmu_bufs, GMU_NBUFS) &&
	       smmu_ctx_up("GMU", &gmu_smmu, gmu_bufs, GMU_NBUFS, GMU_BANK, GMU_ASID, GMU_SLOT, GMU_SID,
	           GMU_TABLE_PAGES, 32);
}

/* ---- level 5 (4b): GMU cold start --------------------------------------------------- */

/* GMU registers, dword offsets from the GPU base (a6xx_gmu.xml, A8XX variants where they differ). */
#define GMU_CM3_ITCM_START        0x1b400u
#define GMU_CM3_DTCM_START        0x1c400u
#define GMU_CORE_FW_VERSION       0x1d3f8u     /* = DTCM_START + 0xff8 */
#define GMU_ICACHE_CONFIG         0x1f400u
#define GMU_DCACHE_CONFIG         0x1f401u
#define GMU_SYS_BUS_CONFIG        0x1f40fu
#define GMU_MRC_GBIF_QOS_CTRL     0x1f50bu
#define GMU_CX_FAL_INTF           0x1f7ecu     /* A8XX */
#define GMU_CX_FALNEXT_INTF       0x1f7edu     /* A8XX */
#define GMU_CM3_SYSRESET          0x1f800u
#define GMU_CM3_BOOT_CONFIG       0x1f801u
#define GMU_CM3_FW_INIT_RESULT    0x1f81cu
#define GMU_CM3_CFG               0x1f82du
#define GMU_HFI_CTRL_STATUS       0x1f980u
#define GMU_HFI_QTBL_INFO         0x1f984u
#define GMU_HFI_QTBL_ADDR         0x1f985u
#define GMU_HFI_CTRL_INIT         0x1f986u
#define GMU_GENERAL_8             0x1f9c8u     /* A8XX */
#define GMU_GENERAL_9             0x1f9c9u     /* A8XX */
#define GMU_GENERAL_10            0x1f9cau     /* A8XX */
#define GMU_AO_HOST_INTR_STATUS   0x23b05u
#define GMU_AHB_FENCE_RANGE_0     0x23b11u
#define GBIF_CX_CONFIG            0x3c00u
#define GBIF_QSB_SIDE0            0x3c03u
#define GMU_DTCM_BASE             0x10004000u  /* a6xx_gmu_fw_load: a650 family, a7xx and a8xx */
#define GMU_CHIPID                0x08020100u  /* a6xx_catalog.c, chip 0x44050a01 */


static uint32_t
gmu_rd(uint32_t dw)
{
	return gpu_rd(gpu_gmu, GMU_REG(dw));
}

static void
gmu_wr(uint32_t dw, uint32_t v)
{
	gpu_wr(gpu_gmu, GMU_REG(dw), v);
}

/* Serve embedded Xiaomi 17 Adreno 840v2 firmware into a kalloc_data buffer. */
static const unsigned char *
gpu_fw_lookup_embedded(const char *name, uint64_t *size)
{
	if (strcmp(name, "gen80200_gmu.bin") == 0) {
		*size = pudding_gen80200_gmu_fw_size;
		return pudding_gen80200_gmu_fw;
	}
	if (strcmp(name, "gen80200_sqe.fw") == 0) {
		*size = sizeof(pudding_adreno840_sqe_fw);
		return pudding_adreno840_sqe_fw;
	}
	if (strcmp(name, "gen80200_aqe.fw") == 0) {
		*size = sizeof(pudding_adreno840_aqe_fw);
		return pudding_adreno840_aqe_fw;
	}
	if (strcmp(name, "gen80200_zap.mbn") == 0) {
		*size = sizeof(pudding_adreno840_zap_fw);
		return pudding_adreno840_zap_fw;
	}
	*size = 0;
	return NULL;
}

static uint8_t *
gpu_fw_file(const char *name, uint64_t *size)
{
	uint64_t len = 0;
	const unsigned char *blob = gpu_fw_lookup_embedded(name, &len);
	if (!blob || !len) {
		printf("[PUGPU]: %s not embedded\n", name);
		return NULL;
	}
	uint8_t *buf = kalloc_data((vm_size_t)len, Z_WAITOK);
	if (!buf) {
		printf("[PUGPU]: %s: kalloc_data(%llu) failed\n", name, len);
		return NULL;
	}
	memcpy(buf, blob, (size_t)len);
	*size = len;
	return buf;
}

static struct gmu_buf *
gmu_buf_for(uint32_t addr, uint32_t size)
{
	for (unsigned i = 0; i < GMU_NBUFS; i++) {
		if (addr >= gmu_bufs[i].iova && size <= gmu_bufs[i].bytes &&
		    addr - gmu_bufs[i].iova <= gmu_bufs[i].bytes - size) {
			return &gmu_bufs[i];
		}
	}
	return NULL;
}

/* a6xx_gmu_fw_load: route each block by address; registers get whole words, read back. */
static bool
gmu_fw_load(const uint8_t *fw, uint64_t len)
{
	unsigned itcm = 0, dtcm = 0, mem = 0, bad = 0;
	for (uint64_t off = 0; off + 16 <= len;) {
		uint32_t h[4];
		memcpy(h, fw + off, 16);
		uint32_t addr = h[0], size = h[1];
		const uint8_t *data = fw + off + 16;
		if (size > len - off - 16) {
			printf("[PUGPU]: fw block at %#llx: size %#x past the end\n", off, size);
			return false;
		}
		off += 16 + (uint64_t)size;
		if (size == 0) {
			continue;
		}
		bool tcm = addr < 0x4000 || (addr >= GMU_DTCM_BASE && addr - GMU_DTCM_BASE < 0x4000);
		if (tcm) {
			if (size < 4) {
				/* Linux writes these bytes too; the full ITCM block after them covers them. */
				printf("[PUGPU]: fw block addr %#x size %u type %#x skipped\n", addr, size, h[2]);
				continue;
			}
			if ((size & 3) || (addr & 3)) {
				printf("[PUGPU]: fw block addr %#x size %#x not word sized\n", addr, size);
				return false;
			}
			uint32_t reg = addr < 0x4000 ? GMU_CM3_ITCM_START + (addr >> 2) :
			    GMU_CM3_DTCM_START + ((addr - GMU_DTCM_BASE) >> 2);
			for (uint32_t k = 0; k < size / 4; k++) {
				uint32_t w;
				memcpy(&w, data + 4 * k, 4);
				gmu_wr(reg + k, w);
			}
			for (uint32_t k = 0; k < size / 4; k++) {
				uint32_t w;
				memcpy(&w, data + 4 * k, 4);
				bad += gmu_rd(reg + k) != w;
			}
			if (addr < 0x4000) {
				itcm += size;
			} else {
				dtcm += size;
			}
			continue;
		}
		struct gmu_buf *b = gmu_buf_for(addr, size);
		if (!b) {
			printf("[PUGPU]: fw block addr %#x size %#x matches no buffer\n", addr, size);
			return false;
		}
		memcpy((void *)(b->va + (addr - b->iova)), data, size);
		clean_dcache64((addr64_t)(b->pa + (addr - b->iova)), size, TRUE);
		mem += size;
	}
	printf("[PUGPU]: GMU firmware loaded: ITCM %#x DTCM %#x memory %#x bytes, %u register words differ, "
	    "core fw version %08x\n", itcm, dtcm, mem, bad, gmu_rd(GMU_CORE_FW_VERSION));
	return bad == 0;
}

/* a6xx_hfi_init: queue table header and three queue headers at the start of the hfi buffer. */
static void
gmu_hfi_init(void)
{
	struct gmu_buf *h = &gmu_bufs[3];
	uint32_t *t = (uint32_t *)h->va;
	bzero(t, (size_t)h->bytes);
	t[0] = 0;               /* version */
	t[1] = 24 + 3 * 48;     /* size: the header and the queue headers, in bytes as Linux writes it */
	t[2] = 24 >> 2;         /* qhdr0_offset */
	t[3] = 48 >> 2;         /* qhdr_size */
	t[4] = 3;               /* num_queues */
	t[5] = 3;               /* active_queues */
	for (uint32_t q = 0; q < 3; q++) {
		uint32_t *qh = t + 6 + 12 * q;
		qh[0] = 1;                                     /* status */
		qh[1] = (uint32_t)h->iova + 0x1000 * (q + 1);  /* iova */
		qh[2] = (10u << 8) | q;                        /* type: CMD 0, RESP 1, DBG 2 (non-legacy) */
		qh[3] = 0x1000 >> 2;                           /* size in dwords */
		qh[6] = 1;                                     /* rx_watermark */
		qh[7] = 1;                                     /* tx_watermark */
		qh[8] = 1;                                     /* rx_request */
	}
	clean_dcache64((addr64_t)h->pa, (unsigned)h->bytes, TRUE);
}

static uint32_t gpu_pm(void);
static bool
gpu_level5(void)
{
	bool ok;
	if (!gpu_gmu) gpu_gmu = ml_io_map(GMU_PA, GMU_SIZE);
	if (!gpu_regs) gpu_regs = ml_io_map(GPU_PA, 0x40000);
	vm_offset_t gbif = gpu_regs ? (gpu_regs + GBIF_CX_CONFIG * 4) : 0;
	if (!gpu_gmu || !gbif) {
		printf("[PUGPU]: GMU or GBIF window not mapped\n");
		return false;
	}
	uint32_t rst = gmu_rd(GMU_CM3_SYSRESET), hfi = gmu_rd(GMU_HFI_CTRL_STATUS);
	uint32_t tcm = gpu_rd(gpu_gmu, 0x03d9e000u + 0x39u * 4 - GMU_PA);
	uint32_t rscc = gpu_rd(gpu_gmu, 0x03d50000u + 0x101u * 4 - GMU_PA);
	if (rst != 1 || (hfi & 1) || tcm || rscc) {
		printf("[PUGPU]: GMU not idle in reset (sysreset %u hfi %08x tcm_ret %u rscc %u): stop\n",
		    rst, hfi, tcm, rscc);
		return false;
	}
	uint64_t fwlen = 0;
	uint8_t *fw = gpu_fw_file("gen80200_gmu.bin", &fwlen);
	if (!fw) {
		return false;
	}

	/* a6xx_gmu_fw_start, a8xx path. */
	gpu_step("GMU: FAL veto, firmware, HFI table, configuration");
	const bool ifpc = (gpu_pm() & 2u) != 0;   /* WG_PM_IFPC, defined below */
	/* KGSL gen8_gmu_register_config: "Init the power state register before GMU turns on GX". Mainline leaves it out. */
	if (ifpc) gmu_wr(0x1f7e9, 0xf);
	gmu_wr(GMU_CX_FALNEXT_INTF, 1);
	gmu_wr(GMU_CX_FAL_INTF, 1);
	bool loaded = gmu_fw_load(fw, fwlen);
	kfree_data(fw, (vm_size_t)fwlen);
	if (!loaded) {
		return false;
	}
	gmu_hfi_init();
	gmu_wr(GMU_CM3_FW_INIT_RESULT, 0);
	gmu_wr(GMU_CM3_BOOT_CONFIG, 0x02);
	gmu_wr(GMU_HFI_QTBL_ADDR, (uint32_t)gmu_bufs[3].iova);
	gmu_wr(GMU_HFI_QTBL_INFO, 1);
	gmu_wr(GMU_AHB_FENCE_RANGE_0, (1u << 31) | (0x32u << 18) | 0x8c0u);
	gmu_wr(GMU_CM3_CFG, 0x4052);
	gmu_wr(GMU_GENERAL_10, GMU_CHIPID);
	gmu_wr(GMU_GENERAL_8, ((uint32_t)gmu_bufs[2].iova & 0xfffff000u) |
	    ((uint32_t)(gmu_bufs[2].bytes / 0x1000 - 1) & 0xffu));
	for (uint32_t i = 0; i < 4; i++) {
		gpu_wr(gbif, 4 * (GBIF_QSB_SIDE0 + i - GBIF_CX_CONFIG), 0x00071e20);   /* a840_gbif */
	}
	gpu_wr(gbif, 0, 0x20023000);    /* a840_gbif GBIF_CX_CONFIG, written again for a8xx */
	gpu_wr(gbif, 0, 0x20023000);
	if (ifpc) {
		gpu_wr(gpu_regs, 0x3c45u * 4, 1u << 3);   /* GBIF_HALT, as KGSL writes it before the GMU boots */
		printf("[PUGPU]: IFPC: rpmh power state %08x gbif halt %08x before the GMU starts\n", gmu_rd(0x1f7e9),
		    gpu_rd(gpu_regs, 0x3c45u * 4));
	}
	gmu_wr(GMU_MRC_GBIF_QOS_CTRL, 0x33);
	gmu_wr(GMU_SYS_BUS_CONFIG, 1);  /* a6xx_gmu_power_config; a8xx returns after these three */
	gmu_wr(GMU_ICACHE_CONFIG, 1);
	gmu_wr(GMU_DCACHE_CONFIG, 1);
	printf("[PUGPU]: GMU config: boot %x qtbl %08x/%x fence %08x cm3_cfg %08x gen10 %08x gen8 %08x "
	    "gbif cx %08x qsb0 %08x qos %x bus/i/d %x%x%x\n", gmu_rd(GMU_CM3_BOOT_CONFIG),
	    gmu_rd(GMU_HFI_QTBL_ADDR), gmu_rd(GMU_HFI_QTBL_INFO), gmu_rd(GMU_AHB_FENCE_RANGE_0),
	    gmu_rd(GMU_CM3_CFG), gmu_rd(GMU_GENERAL_10), gmu_rd(GMU_GENERAL_8), gpu_rd(gbif, 0),
	    gpu_rd(gbif, 4 * (GBIF_QSB_SIDE0 - GBIF_CX_CONFIG)), gmu_rd(GMU_MRC_GBIF_QOS_CTRL),
	    gmu_rd(GMU_SYS_BUS_CONFIG), gmu_rd(GMU_ICACHE_CONFIG), gmu_rd(GMU_DCACHE_CONFIG));

	/* a6xx_gmu_start. */
	uint32_t ver = gmu_rd(GMU_CORE_FW_VERSION);
	uint32_t mask = ver <= 0x20010004 ? 0xffffffffu : 0x1ffu, want = ver <= 0x20010004 ? 0xbabefaceu : 0x100u;
	gmu_wr(GMU_CM3_SYSRESET, 1);
	gmu_wr(GMU_GENERAL_9, 0);
	gpu_step("GMU: release CM3 reset");
	gmu_wr(GMU_CM3_SYSRESET, 0);
	uint32_t r = gpu_poll(gpu_gmu, GMU_REG(GMU_CM3_FW_INIT_RESULT), mask, want, 100000, &ok);
	printf("[PUGPU]: GMU fw init result %08x (want %#x under mask %#x) %s; ao_host_irq %08x\n", r, want,
	    mask, ok ? "BOOTED" : "TIMED OUT", gmu_rd(GMU_AO_HOST_INTR_STATUS));
	if (!ok) {
		gmu_wr(GMU_CM3_SYSRESET, 1);
		return false;
	}

	/* a6xx_gmu_hfi_start. */
	gmu_wr(GMU_HFI_CTRL_INIT, 1);
	r = gpu_poll(gpu_gmu, GMU_REG(GMU_HFI_CTRL_STATUS), 1, 1, 10000, &ok);
	printf("[PUGPU]: GMU HFI ctrl status %08x %s\n", r, ok ? "READY" : "NOT READY");
	const uint32_t *log = (const uint32_t *)gmu_bufs[2].va;
	flush_dcache64((addr64_t)gmu_bufs[2].pa, 64, TRUE);
	printf("[PUGPU]: GMU log %08x %08x %08x %08x %08x %08x %08x %08x\n", log[0], log[1], log[2], log[3],
	    log[4], log[5], log[6], log[7]);
	return ok;
}

/* ---- level 6 (4c): HFI transport and the perf table --------------------------------- */

#define GMU_GMU2HOST_INTR_CLR     0x1f991u
#define GMU_GMU2HOST_INTR_INFO    0x1f992u
#define GMU_GMU2HOST_INTR_MASK    0x1f993u
#define GMU_HOST2GMU_INTR_SET     0x1f994u

/*
 * wuji: GPU power management the way KGSL does it on this GPU, boot-arg wg-pm (default 0):
 *   1  the GMU and hub clocks follow the DDR vote (gmu_core_scale_gmu_frequency)
 *   2  IFPC: the GMU turns GX off after 300 us without work (gen8_hfi_send_ifpc_feature_ctrl, upstream ADRENO_QUIRK_IFPC)
 * With IFPC, OOB GPU_SET is held from level 8 to the end of level 14 (as hw_init under upstream's OOB) and released there;
 * after that every CPU access to a GX register takes gpu_gx_get, or is the fenced WPTR write, or runs under KEEPALIVE.
 */
#define WG_PM_GMUCLK 1u
#define WG_PM_IFPC   2u
#define WG_PM_NOIRQ  8u        /* experiment: the GPU's interrupt line is masked before GX is released */
#define WG_PM_RAILS  16u       /* experiment: the apps RSC holds CX, MX and the GPU's top DDR votes before GX is released */
#define WG_PM_TRACE  4u        /* IFPC start in logged steps, a second or more apart, so the log on disk names the last one */
static uint32_t gpu_top_bcm[8][2], gpu_top_bcms;   /* the highest bandwidth row: address, command */
static bool gpu_oob_held;      /* bring-up: OOB GPU_SET stays set between the levels (IFPC only) */
static bool gpu_ifpc_live;     /* the restore list is written and the bring-up's OOB is released */
static uint32_t gpu_gx_refs;
static lck_grp_t gpu_gx_grp;
static lck_mtx_t gpu_gx_lock;

static uint32_t
gpu_pm(void)
{
	static int32_t pm = -1;
	if (pm < 0) {
		uint32_t v = 0;
		(void)PE_parse_boot_argn("wg-pm", &v, sizeof(v));
		pm = (int32_t)(v & 0xffu);
	}
	return (uint32_t)pm;
}

/* a6xx_gmu_set_oob(GMU_OOB_GPU_SET), non-legacy bits. */
static bool
gpu_oob_request(void)
{
	bool ok;
	gmu_wr(GMU_HOST2GMU_INTR_SET, 1u << 30);
	(void)gpu_poll(gpu_gmu, GMU_REG(GMU_GMU2HOST_INTR_INFO), 1u << 31, 1u << 31, 100000, &ok);
	gmu_wr(GMU_GMU2HOST_INTR_CLR, 1u << 31);
	return ok;
}

static bool
gpu_oob_up(void)
{
	if (gpu_oob_held) return true;
	const bool ok = gpu_oob_request();
	gpu_oob_held = ok && (gpu_pm() & WG_PM_IFPC);
	return ok;
}

static void
gpu_oob_down(void)
{
	if (!gpu_oob_held) gmu_wr(GMU_HOST2GMU_INTR_SET, 1u << 31);
}

/* Runtime: GX on and kept on until gpu_gx_put. Thread context. Free without IFPC (level 14 holds the OOB for good). */
static bool
gpu_gx_get(void)
{
	if (!gpu_ifpc_live) return true;
	lck_mtx_lock(&gpu_gx_lock);
	bool ok = gpu_gx_refs > 0 || gpu_oob_request();
	if (ok) {
		gpu_gx_refs++;
	} else {
		gmu_wr(GMU_HOST2GMU_INTR_SET, 1u << 31);
		GPU_LOG("[PUGPU] IFPC: OOB GPU_SET not acked, GX registers left alone\n");
	}
	lck_mtx_unlock(&gpu_gx_lock);
	return ok;
}

static void
gpu_gx_put(void)
{
	if (!gpu_ifpc_live) return;
	lck_mtx_lock(&gpu_gx_lock);
	if (gpu_gx_refs && --gpu_gx_refs == 0) gmu_wr(GMU_HOST2GMU_INTR_SET, 1u << 31);
	lck_mtx_unlock(&gpu_gx_lock);
}
#define HFI_QUEUE_DWORDS          1024u
#define HFI_F2H_MSG_ERROR         100u
#define HFI_H2F_MSG_TABLE         15u
#define HFI_TABLE_GPU_PERF        1u

/*
 * Wuji native OPPs. Live KGSL frequencies match both DT tables 2 and 3,
 * including all rail levels, ACD values and bandwidth ranges. Keep the
 * known N+off wire layout (19 with 1300 MHz, as Android).
 */
struct gpu_opp { uint32_t hz, level, acd; uint8_t bw, bw_min, bw_max; };
static const struct gpu_opp gpu_opps_legacy[] __attribute__((section("__DATA_CONST,__const"))) = {
	{ 160000000, 0x32, 0x0, 1, 1, 1 },
	{ 191000000, 0x33, 0x0, 1, 1, 2 },
	{ 222000000, 0x34, 0x0, 1, 1, 2 },
	{ 282000000, 0x36, 0xca2e5ffd, 2, 1, 2 },
	{ 342000000, 0x38, 0xe22a5ffd, 2, 1, 2 },
	{ 382000000, 0x3c, 0xa22c5ffd, 2, 1, 2 },
	{ 422000000, 0x40, 0xa22c5ffd, 3, 2, 5 },
	{ 461000000, 0x4c, 0xe82e5ffd, 3, 2, 5 },
	{ 500000000, 0x50, 0xe82c5ffd, 3, 2, 5 },
	{ 578000000, 0x80, 0xc02c5ffd, 3, 3, 7 },
	{ 646000000, 0x90, 0xc02c5ffd, 5, 3, 7 },
	{ 726000000, 0xc0, 0x882f5ffd, 5, 5, 8 },
	{ 826000000, 0xe0, 0xa82c5ffd, 7, 6, 9 },
	{ 902000000, 0x100, 0xa82b5ffd, 7, 6, 9 },
	{ 1000000000, 0x180, 0x882a5ffd, 9, 8, 10 },
	{ 1050000000, 0x1a0, 0x88295ffd, 9, 8, 10 },
	{ 1100000000, 0x1b0, 0x88295ffd, 11, 10, 11 },
	{ 1200000000, 0x1c0, 0xa02e5ffd, 11, 10, 11 },
	{ 1300000000, 0x1c4, 0x802d5ffd, 11, 11, 11 },   /* DT pwrlevels-2 and -3 @0; on wuji's live KGSL list */
};
/* gpu-hyper: adapted from ios-hyper drivers/board/adreno_gen8.c gpu_speeds[] (APSL-2.0, from dada's hakios Adreno driver):
 * bin 0xfc's levels without 191, 282 and 461 MHz, so 15 levels + off fit KGSL's 16. Indices: 1 160, 2 222, 3 342, 4 382,
 * 5 422, 6 500, 7 578, 8 646, 9 726, 10 826, 11 902, 12 1000, 13 1050, 14 1100, 15 1200 MHz. */
static const struct gpu_opp gpu_opps_kgsl[] __attribute__((section("__DATA_CONST,__const"))) = {
	{ 160000000, 0x32, 0x0, 1, 1, 1 },
	{ 222000000, 0x34, 0x0, 1, 1, 2 },
	{ 342000000, 0x38, 0xe22a5ffd, 2, 1, 2 },
	{ 382000000, 0x3c, 0xa22c5ffd, 2, 1, 2 },
	{ 422000000, 0x40, 0xa22c5ffd, 3, 2, 5 },
	{ 500000000, 0x50, 0xe82c5ffd, 3, 2, 5 },
	{ 578000000, 0x80, 0xc02c5ffd, 3, 3, 7 },
	{ 646000000, 0x90, 0xc02c5ffd, 5, 3, 7 },
	{ 726000000, 0xc0, 0x882f5ffd, 5, 5, 8 },
	{ 826000000, 0xe0, 0xa82c5ffd, 7, 6, 9 },
	{ 902000000, 0x100, 0xa82b5ffd, 7, 6, 9 },
	{ 1000000000, 0x180, 0x882a5ffd, 9, 8, 10 },
	{ 1050000000, 0x1a0, 0x88295ffd, 9, 8, 10 },
	{ 1100000000, 0x1b0, 0x88295ffd, 11, 10, 11 },
	{ 1200000000, 0x1c0, 0xa02e5ffd, 11, 10, 11 },
};
struct gmu_opp { uint32_t hz, level; };
static const struct gmu_opp gmu_opps_legacy[] __attribute__((section("__DATA_CONST,__const"))) = {
	{ 475000000, 0x38 }, { 575000000, 0x40 }, { 700000000, 0x80 }, { 750000000, 0x100 },
};
/* gpu-hyper: ios-hyper gmu_speeds[] (APSL-2.0) and UniXNU-myron mhf_gmu_levels: off + 475 + 700 MHz. */
static const struct gmu_opp gmu_opps_kgsl[] __attribute__((section("__DATA_CONST,__const"))) = {
	{ 475000000, 0x38 }, { 700000000, 0x80 },
};
#define GPU_NLEGACY ((uint32_t)(sizeof(gpu_opps_legacy) / sizeof(gpu_opps_legacy[0])))
#define GPU_NKGSL   ((uint32_t)(sizeof(gpu_opps_kgsl) / sizeof(gpu_opps_kgsl[0])))
#define NGPU_MAX    (1 + GPU_NLEGACY)     /* with the "off" level */
#define NGMU_MAX    (1 + (uint32_t)(sizeof(gmu_opps_legacy) / sizeof(gmu_opps_legacy[0])))
_Static_assert(GPU_NKGSL + 1 <= 16, "KGSL: at most 16 GX entries with off");
_Static_assert(sizeof(gmu_opps_kgsl) / sizeof(gmu_opps_kgsl[0]) + 1 <= 4, "a6xx_hfi.h cx_votes[4]");
#define WUJI_F_GPU_GOV          0x00000010u   /* gpu-hyper: the governor (no pandora_gpu_perf) or the step test (with it) */
#define WUJI_F_GPU_LEGACY_TABLE 0x08000000u   /* gpu-hyper: the 18+off / 4+off table and the old behaviour (rollback) */
static const char gpu_wuji_f_arg[] __attribute__((section("__DATA_CONST,__const"))) = "wuji-f";
/*
 * gpu-hyper bisect (apfs-135: the full kgsl profile reset at a fixed 500 MHz after ~165 s, the legacy control ran 600 s): the
 * profile is built from three independent parts chosen at compile time, WUJI_GPU_VARIANT (default 0 = legacy, as before):
 *   1  ACV perfmode only from 10687500 KBps (else every level)
 *   2  GMU levels off + 475 + 700 (else the DT's four)
 *   4  the 15-level GPU table (else the 18 levels)
 * 7 is the apfs-135 kgsl profile. wuji-f 0x8000000 forces 0 whatever was built.
 */
#ifndef WUJI_GPU_VARIANT
#define WUJI_GPU_VARIANT 0u
#endif
#define GPU_VAR_ACV  1u
#define GPU_VAR_GMU2 2u
#define GPU_VAR_GX15 4u
static const struct gpu_opp *gpu_opps = (WUJI_GPU_VARIANT & GPU_VAR_GX15) ? gpu_opps_kgsl : gpu_opps_legacy;
static const struct gmu_opp *gmu_opps = (WUJI_GPU_VARIANT & GPU_VAR_GMU2) ? gmu_opps_kgsl : gmu_opps_legacy;
static uint32_t gpu_ngpu = (WUJI_GPU_VARIANT & GPU_VAR_GX15) ? 1 + GPU_NKGSL : NGPU_MAX;
static uint32_t gpu_ngmu = (WUJI_GPU_VARIANT & GPU_VAR_GMU2) ? 3 : NGMU_MAX, gpu_wf;
static uint32_t gpu_variant = WUJI_GPU_VARIANT;
static bool gpu_legacy;     /* wuji-f 0x8000000: everything as before, the governor bit ignored */
#define NGPU gpu_ngpu      /* with the "off" level */
#define NGMU gpu_ngmu

static void
gpu_table_pick(void)
{
	static bool picked;
	if (picked) return;
	picked = true;
	(void)PE_parse_boot_argn(gpu_wuji_f_arg, &gpu_wf, sizeof(gpu_wf));
	gpu_legacy = (gpu_wf & WUJI_F_GPU_LEGACY_TABLE) != 0;
	if (gpu_legacy) {
		gpu_variant = 0;
		gpu_opps = gpu_opps_legacy;
		gmu_opps = gmu_opps_legacy;
		gpu_ngpu = NGPU_MAX;
		gpu_ngmu = NGMU_MAX;
	}
	GPU_LOG("[PUGPU] table: variant %u (built %u)%s, %u GX levels + off (%u..%u MHz), %u GMU levels + off, ACV perfmode %s "
	    "(wuji-f %#x)\n", gpu_variant, (unsigned)WUJI_GPU_VARIANT, gpu_legacy ? " forced legacy by wuji-f 0x8000000" : "", gpu_ngpu - 1,
	    gpu_opps[0].hz / 1000000, gpu_opps[gpu_ngpu - 2].hz / 1000000, gpu_ngmu - 1,
	    (gpu_variant & GPU_VAR_ACV) ? ">= 10687500 KBps" : "every level", gpu_wf);
}

/* The highest level of the active table at or under legacy level L's frequency (pandora_gpu_perf keeps the legacy indices). */
static uint32_t
gpu_perf_from_legacy(uint32_t l)
{
	l = MAX(1u, MIN(l, GPU_NLEGACY));
	const uint32_t hz = gpu_opps_legacy[l - 1].hz;
	uint32_t p = 1;
	for (uint32_t i = 1; i < NGPU; i++) {
		if (gpu_opps[i - 1].hz <= hz) p = i;
	}
	return p;
}

static uint32_t hfi_seq;

/* cmd-db aux data of a .lvl resource: u16 levels. */
static unsigned
gpu_lvl(const char *res, uint16_t *out, unsigned max)
{
	uint32_t addr, aux, len;
	if (!gpu_db || cmddb_find(res, &addr, &aux, &len)) {
		return 0;
	}
	unsigned n = MIN(len / 2, max);
	for (unsigned k = 0; k < n; k++) {
		out[k] = db16(aux + 2 * k);
	}
	return n;
}

/* a6xx_gmu_rpmh_arc_votes_init for one level; false if the primary list has no such level. */
static bool
arc_vote(uint32_t level, const uint16_t *pri, unsigned np, const uint16_t *sec, unsigned ns, uint32_t *vote)
{
	unsigned p = 0, s = 0, j;
	for (j = 0; j < np; j++) {
		if (pri[j] >= level) {
			p = j;
			break;
		}
	}
	if (j == np) {
		return false;
	}
	for (j = 0; j < ns; j++) {
		if (sec[j] >= level) {
			s = j;
			break;
		} else if (sec[j]) {
			s = j;
		}
	}
	*vote = ((uint32_t)(pri[p] & 0xffff) << 16) | (s << 8) | p;
	return true;
}

static uint32_t *
hfi_q(unsigned q)
{
	return (uint32_t *)gmu_bufs[3].va + 6 + 12 * q;
}

static void
hfi_clean(const void *va, size_t len)
{
	addr64_t pa = gmu_bufs[3].pa + ((vm_offset_t)va - gmu_bufs[3].va);
	clean_dcache64(pa, (unsigned)len, TRUE);
}

static void
hfi_inval(const void *va, size_t len)
{
	addr64_t pa = gmu_bufs[3].pa + ((vm_offset_t)va - gmu_bufs[3].va);
	flush_dcache64(pa, (unsigned)len, TRUE);
}


/*
 * wuji: ACD (adaptive clock distribution), as upstream a6xx_gmu_acd_probe / a6xx_hfi_enable_acd and as wuji's Android
 * (kgsl acd=1). Without it every boot that let DCVS reach 578 MHz (GX level 0x80, NOM) or above reset hard (apfs-71..78);
 * 500 MHz and below ran. The AOSS is told first over QMP ("{class: gpu, res: acd, val: 1}", UniXNU-sheng's QcomQmp.c, AOP
 * doorbell IPCC client 0 signal 0), then HFI_FEATURE_ACD and the table: per level with a qcom,acd-level (wuji DT bin 1..3,
 * the same values for these levels), a bit in enable_by_level and the value, in level order. Boot-arg wuji-gpu-acd=0: off.
 */
#include "QcomQmp.h"
#define HFI_H2F_FEATURE_CTRL 11u
#define HFI_H2F_MSG_ACD      7u
#define HFI_FEATURE_ACD      12u
#define WUJI_AOSS_PA 0xc300000u
#define WUJI_IPCC_PA 0x1106000u
static vm_offset_t gpu_ipcc_va;
static uint32_t gpu_acd_on;
static void gpu_kick_aop(void *ctx) { (void)ctx; *(volatile uint32_t *)(gpu_ipcc_va + 0x0c) = 0; }
static bool hfi_send(uint32_t id, uint32_t *msg, uint32_t dwords);

static bool
gpu_aoss_acd(void)
{
	static QcomQmp q;
	vm_offset_t aoss = ml_io_map(WUJI_AOSS_PA, 0x1000);
	if (!gpu_ipcc_va) gpu_ipcc_va = ml_io_map(WUJI_IPCC_PA, 0x1000);
	if (!aoss || !gpu_ipcc_va) return false;
	qcom_qmp_init(&q, (volatile uint32_t *)aoss, 0x400, gpu_kick_aop, NULL);
	int st = QcomQmpIdle;
	for (unsigned t = 0; t < 1000 && (st = qcom_qmp_step(&q)) != QcomQmpOpen && st >= 0; t++) delay(1000);
	if (st != QcomQmpOpen) {
		printf("[PUGPU]: ACD: AOSS QMP channel not open (state %d)\n", st);
		return false;
	}
	st = qcom_qmp_send(&q, "{class: gpu, res: acd, val: 1}");
	for (unsigned t = 0; t < 1000 && st == QcomQmpSending; t++) { delay(1000); st = qcom_qmp_step(&q); }
	if (st != QcomQmpOpen) {
		qcom_qmp_abandon(&q);
		printf("[PUGPU]: ACD: AOSS did not take the message (state %d)\n", st);
		return false;
	}
	return true;
}

static void
gpu_acd_enable(void)
{
	uint32_t on = 1;
	(void)PE_parse_boot_argn("wuji-gpu-acd", &on, sizeof(on));
	if (!on) {
		printf("[PUGPU]: ACD off (wuji-gpu-acd=0)\n");
		return;
	}
	if (!gpu_aoss_acd()) return;
	static uint32_t ctrl[4], table[5 + 32];
	ctrl[1] = HFI_FEATURE_ACD; ctrl[2] = 1; ctrl[3] = 0;
	bool ok = hfi_send(HFI_H2F_FEATURE_CTRL, ctrl, 4);
	uint32_t n = 0, mask = 0;
	bzero(table, sizeof(table));
	table[1] = 1;   /* version */
	table[3] = 1;   /* stride */
	for (uint32_t i = 1; i < NGPU; i++) {   /* gpu-hyper: per level of the active table (struct gpu_opp .acd) */
		if (!gpu_opps[i - 1].acd) continue;
		mask |= 1u << i;
		table[5 + n++] = gpu_opps[i - 1].acd;
	}
	table[2] = mask; table[4] = n;
	bool ok2 = ok && hfi_send(HFI_H2F_MSG_ACD, table, 5 + 32);
	gpu_acd_on = ok2;
	printf("[PUGPU]: ACD: AOSS told, FEATURE_CTRL %s, table (%u levels, mask %05x) %s\n", ok ? "ACKED" : "NOT ACKED", n,
	    mask, ok2 ? "ACKED" : "NOT ACKED");
}

/*
 * wuji: CLX and IFF/PCLX current limiting, upstream a6xx_hfi_enable_clx / a6xx_hfi_enable_iff_pclx with a8xx_catalog.c's
 * a840_clx_tbl and a840_limits (wuji's Android: kgsl clx=1, bcl=1). Boot-arg wuji-gpu-clx=0: off (the SCM request too).
 */
#define HFI_H2F_MSG_CLX_TBL   8u
#define HFI_H2F_MSG_TABLE_ID  15u
#define HFI_FEATURE_CLX       21u
#define HFI_FEATURE_IFF_PCLX  32u
#define HFI_TABLE_LIMITS_MIT  10u
#define CLX_DATA(irated, num_phases, clx_path, extd_intf) \
	(((uint32_t)(extd_intf) << 29) | ((uint32_t)(clx_path) << 28) | ((uint32_t)(num_phases) << 22) | ((uint32_t)(irated) << 16))
#define LIMIT(feature, domain, en, sid, mit, cur) \
	(uint32_t)(feature) | ((uint32_t)(domain) << 8), (en), 0, 0, 0, (sid), (mit), (cur)

/* KGSL gen8_hfi_send_bcl_feature_ctrl: HFI_FEATURE_BCL with gen8_2_x bcl_data (response type 1, throttle 83/75/62). */
#define HFI_FEATURE_BCL       11u
#define GEN8_2_X_BCL_DATA     ((62u << 15) | (75u << 8) | (83u << 1) | 0x1u)
static void
gpu_bcl_enable(void)
{
	uint32_t on = 1;
	(void)PE_parse_boot_argn("wuji-gpu-bcl", &on, sizeof(on));
	if (!on || !gpu_tz_regs_ok) {
		printf("[PUGPU]: BCL off (%s)\n", on ? "GPU_INIT_REGS failed" : "wuji-gpu-bcl=0");
		return;
	}
	static uint32_t ctrl[4];
	ctrl[1] = HFI_FEATURE_BCL; ctrl[2] = 1; ctrl[3] = GEN8_2_X_BCL_DATA;
	const bool ok = hfi_send(HFI_H2F_FEATURE_CTRL, ctrl, 4);
	printf("[PUGPU]: BCL: FEATURE_CTRL %s (data %08x)\n", ok ? "ACKED" : "NOT ACKED", GEN8_2_X_BCL_DATA);
}

static void
gpu_clx_enable(void)
{
	uint32_t on = 0;   /* gpufix: wuji-gpu-clx=1 to enable */
	(void)PE_parse_boot_argn("wuji-gpu-clx", &on, sizeof(on));
	if (!on || !gpu_tz_regs_ok) {
		printf("[PUGPU]: CLX off (%s)\n", on ? "GPU_INIT_REGS failed" : "wuji-gpu-clx=0");
		return;
	}
	static uint32_t ctrl[4], clx[2 + 12], ctrl2[4];
	static uint32_t lim[3 + 2 + 4 * 8] = {
		0, 0, HFI_TABLE_LIMITS_MIT, 4, 8,
		LIMIT(0, 0, 1, 12, 5, 6000),        /* GMU_MIT_IFF, GX */
		LIMIT(0, 1, 1, 9, 2000, 6000),      /* GMU_MIT_IFF, MX */
		LIMIT(1, 0, 1, 7, 3, 30000),        /* GMU_MIT_PCLX, GX */
		LIMIT(1, 1, 0, 7, 3, 6000),         /* GMU_MIT_PCLX, MX (off) */
	};
	ctrl[1] = HFI_FEATURE_CLX; ctrl[2] = 1; ctrl[3] = 0;
	const bool ok = hfi_send(HFI_H2F_FEATURE_CTRL, ctrl, 4);
	const uint32_t tbl[13] = {
		(2u << 16) | 1,
		CLX_DATA(60, 5, 1, 1), 0, 0, 1, 0, 100,     /* GX domain */
		CLX_DATA(60, 1, 1, 1), 0, 0, 1, 0, 50,      /* MXG domain */
	};
	for (unsigned i = 0; i < 13; i++) clx[1 + i] = tbl[i];
	const bool ok2 = ok && hfi_send(HFI_H2F_MSG_CLX_TBL, clx, 14);
	ctrl2[1] = HFI_FEATURE_IFF_PCLX; ctrl2[2] = 1; ctrl2[3] = 0;
	const bool ok3 = ok2 && hfi_send(HFI_H2F_FEATURE_CTRL, ctrl2, 4);
	const bool ok4 = ok3 && hfi_send(HFI_H2F_MSG_TABLE_ID, lim, (uint32_t)(sizeof(lim) / 4));
	printf("[PUGPU]: CLX: FEATURE_CTRL %s, table %s; IFF_PCLX %s, limits table %s\n", ok ? "ACKED" : "NOT ACKED",
	    ok2 ? "ACKED" : "NOT ACKED", ok3 ? "ACKED" : "NOT ACKED", ok4 ? "ACKED" : "NOT ACKED");
}

/* KGSL gen8_hfi_send_ifpc_feature_ctrl with GEN8_GMU_LONG_IFPC_HYST (300 us of 19.2 MHz ticks). */
#define HFI_FEATURE_IFPC      9u
static void
gpu_ifpc_enable(void)
{
	if (!(gpu_pm() & WG_PM_IFPC)) return;
	static uint32_t ctrl[4];
	ctrl[1] = HFI_FEATURE_IFPC; ctrl[2] = 1; ctrl[3] = 0x1680u;
	const bool ok = hfi_send(HFI_H2F_FEATURE_CTRL, ctrl, 4);
	printf("[PUGPU]: IFPC: FEATURE_CTRL %s (hysteresis 300 us)\n", ok ? "ACKED" : "NOT ACKED");
}

/*
 * gmu_core_scale_gmu_frequency (KGSL): the GMU clock follows the DDR vote, wuji DT qcom,gmu-perf-ddr-bw 5285156 / 6074218 / 10687500
 * KBps -> qcom,gmu-freq-table 475 / 575 / 700 / 750 MHz (CX levels 0x38 / 0x40 / 0x80 / 0x100), the hub clock with it (hub_opp_table
 * 150 / 200 / 300 / 400 MHz). The RCG stays on PLL0's even output and PLL0 itself slews (Linux __alpha_pll_trion_set_rate with the
 * Lucid 5LPE latch bits, gpucc-kaanapali.c tables). CX comes first: one apps vote at 0x180, the DT's boot proxy level, above every level.
 */
#include "Sm8850Platform/Sm8850Rpmh.h"
static const struct { uint32_t kbps, mhz, l, alpha, hub_cfg, hub_mhz; } gmu_clks[] __attribute__((section("__DATA_CONST,__const"))) = {
	{ 0,        475, 0x31, 0x7aaa, 0x603, 150 },
	{ 5285156,  575, 0x3b, 0xe556, 0x505, 200 },
	{ 6074218,  700, 0x48, 0xeaab, 0x503, 300 },
	{ 10687500, 750, 0x4e, 0x2000, 0x502, 400 },
};
static uint32_t gmu_clk_at, gmu_clk_moves, gmu_clk_mhz = 475;
static bool gmu_clk_off;

static bool
gpu_pll0_rate(uint32_t l, uint32_t alpha)
{
	gpu_wr(gpu_cc, 0x10, (gpu_rd(gpu_cc, 0x10) & ~0xffffu) | l);
	gpu_wr(gpu_cc, 0x14, alpha);
	gpu_wr(gpu_cc, 0x0, gpu_rd(gpu_cc, 0x0) | (1u << 14));          /* latch the input */
	__asm__ volatile ("dsb sy" ::: "memory");
	delay(1);
	const bool ack = (gpu_rd(gpu_cc, 0x0) & (1u << 13)) != 0;
	gpu_wr(gpu_cc, 0x0, gpu_rd(gpu_cc, 0x0) & ~(1u << 14));
	bool lock;
	(void)gpu_poll(gpu_cc, 0x0, 1u << 31, 1u << 31, 1500, &lock);
	delay(100);
	return ack && lock;
}

/* Thread context, after the DDR vote was taken. */
static void
gpu_gmu_clock(uint32_t kbps)
{
	static bool ready;
	if (!(gpu_pm() & WG_PM_GMUCLK) || gmu_clk_off) return;
	if (!ready) {
		ready = true;
		uint32_t mx = 0, cx = 0;
		const int e1 = wuji_rpmh_arc("mx.lvl", 0x180, &mx), e2 = wuji_rpmh_arc("cx.lvl", 0x180, &cx);
		const bool pll = (gpu_rd(gpu_cc, GPUCC_GMU_RCG + 4u) & 0x700u) == 0x200u && (gpu_rd(gpu_cc, 0x0) & (1u << 31));
		gmu_clk_off = e1 || e2 || !pll;
		GPU_LOG("[PUGPU] GMU clock: mx.lvl index %u (%d), cx.lvl index %u (%d), pll0 %s: scaling %s\n", mx, e1, cx, e2, pll ? "ok" : "not used",
		    gmu_clk_off ? "off" : "on");
		if (gmu_clk_off) return;
	}
	uint32_t want = 0;
	for (uint32_t i = 1; i < sizeof(gmu_clks) / sizeof(gmu_clks[0]); i++) if (kbps >= gmu_clks[i].kbps) want = i;
	if (want == gmu_clk_at) return;
	const bool ok = gpu_pll0_rate(gmu_clks[want].l, gmu_clks[want].alpha) && gpu_set_rcg(GPUCC_HUB_RCG, gmu_clks[want].hub_cfg);
	if (gmu_clk_moves++ < 12 || !ok) {
		GPU_LOG("[PUGPU] GMU clock %u -> %u MHz, hub %u MHz%s (pll0 %08x l %08x alpha %08x)\n", gmu_clk_mhz, gmu_clks[want].mhz,
		    gmu_clks[want].hub_mhz, ok ? "" : " FAILED, scaling ends", gpu_rd(gpu_cc, 0x0), gpu_rd(gpu_cc, 0x10), gpu_rd(gpu_cc, 0x14));
	}
	gmu_clk_at = want;
	gmu_clk_mhz = gmu_clks[want].mhz;
	gmu_clk_off = !ok;
}

/* a6xx_hfi_send_msg: msg[0] is filled with the header; true when the GMU acked without error. */
static bool
hfi_send(uint32_t id, uint32_t *msg, uint32_t dwords)
{
	uint32_t *cq = hfi_q(0), *rq = hfi_q(1);
	uint32_t *cdata = (uint32_t *)(gmu_bufs[3].va + 0x1000), *rdata = (uint32_t *)(gmu_bufs[3].va + 0x2000);
	uint32_t seq = (++hfi_seq) % 0xfff;
	msg[0] = (seq << 20) | (dwords << 8) | id;

	/* a6xx_hfi_queue_write */
	hfi_inval(cq, 48);
	uint32_t w = cq[11], r = cq[10];
	if (w >= HFI_QUEUE_DWORDS || r >= HFI_QUEUE_DWORDS) {   /* wuji: never index cdata with a corrupt header */
		GPU_LOG("[PUGPU]: HFI command queue header bad (r %u w %u)\n", r, w);
		return false;
	}
	uint32_t space = (r - w - 1) & (HFI_QUEUE_DWORDS - 1);
	if (space < dwords) {
		printf("[PUGPU]: HFI command queue full (r %u w %u)\n", r, w);
		return false;
	}
	for (uint32_t i = 0; i < dwords; i++) {
		cdata[w] = msg[i];
		w = (w + 1) % HFI_QUEUE_DWORDS;
	}
	for (; w % 4; w = (w + 1) % HFI_QUEUE_DWORDS) {
		cdata[w] = 0xfafafafa;
	}
	hfi_clean(cdata, 0x1000);
	__asm__ volatile ("dsb sy" ::: "memory");
	cq[11] = w;
	hfi_clean(cq, 48);
	__asm__ volatile ("dsb sy" ::: "memory");
	gmu_wr(GMU_HOST2GMU_INTR_SET, 1);

	/* a6xx_hfi_wait_for_ack */
	for (unsigned tries = 0; tries < 8; tries++) {
		bool ok;
		uint32_t info = gpu_poll(gpu_gmu, GMU_REG(GMU_GMU2HOST_INTR_INFO), 1, 1, 1000000, &ok);
		if (!ok) {
			printf("[PUGPU]: HFI id %u seq %u: no response (intr info %08x, cmd r %u w %u)\n", id, seq,
			    info, (hfi_inval(cq, 48), cq[10]), cq[11]);
			return false;
		}
		gmu_wr(GMU_GMU2HOST_INTR_CLR, 1);
		/* wuji: bounded (a queue holds at most HFI_QUEUE_DWORDS / 4 messages), and only with sane indices: a zero-size
		 * header used to leave the read index where it was and spin here for good. */
		for (unsigned drained = 0; ; drained++) {
			hfi_inval(rq, 48);
			hfi_inval(rdata, 0x1000);
			uint32_t ri = rq[10];
			if (ri >= HFI_QUEUE_DWORDS || rq[11] >= HFI_QUEUE_DWORDS || drained >= HFI_QUEUE_DWORDS / 4) {
				GPU_LOG("[PUGPU]: HFI response queue bad (r %u w %u, %u drained)\n", ri, rq[11], drained);
				return false;
			}
			if (ri == rq[11]) {
				rq[8] = 1;      /* rx_request */
				hfi_clean(rq, 48);
				break;
			}
			uint32_t resp[19] = {0}, hdr = rdata[ri], size = (hdr >> 8) & 0xff;
			if (size == 0 || size > 19) {
				printf("[PUGPU]: HFI response size %u too large (hdr %08x)\n", size, hdr);
				return false;
			}
			for (uint32_t i = 0; i < size; i++) {
				resp[i] = rdata[ri];
				ri = (ri + 1) % HFI_QUEUE_DWORDS;
			}
			ri = ((ri + 3) & ~3u) % HFI_QUEUE_DWORDS;
			__asm__ volatile ("dsb sy" ::: "memory");
			rq[10] = ri;
			hfi_clean(rq, 48);
			if ((resp[0] & 0xff) == HFI_F2H_MSG_ERROR) {
				printf("[PUGPU]: HFI firmware error packet: code %u (%08x %08x)\n", resp[1], resp[2],
				    resp[3]);
				continue;
			}
			uint32_t rseq = (resp[1] >> 20) & 0xfff;
			{
				static uint32_t hfi_post_logs;
				if (!gpu_ready || resp[2] != 0 || rseq != seq || hfi_post_logs < 32u) {
					if (gpu_ready && resp[2] == 0 && rseq == seq) {
						hfi_post_logs++;
					}
					printf("[PUGPU]: HFI response %08x for %08x error %u\n", resp[0], resp[1], resp[2]);
				}
			}
			if (rseq != seq) {
				continue;
			}
			return resp[2] == 0;
		}
	}
	return false;
}

/* a8xx_hfi_send_perf_table. */
static bool
gpu_level6(void)
{
	static uint16_t gfx[32], gmxc[32], mx[32], cx[32];
	unsigned ngfx = gpu_lvl("gfx.lvl", gfx, 32), ngmxc = gpu_lvl("gmxc.lvl", gmxc, 32);
	unsigned nmx = gpu_lvl("mx.lvl", mx, 32), ncx = gpu_lvl("cx.lvl", cx, 32);
	const uint16_t *sec = ngmxc ? gmxc : mx;
	unsigned nsec = ngmxc ? ngmxc : nmx;
	printf("[PUGPU]: levels gfx %u gmxc %u mx %u cx %u\n", ngfx, ngmxc, nmx, ncx);
	if (!ngfx || !nmx || !ncx || !nsec) {
		return false;
	}
	static uint32_t msg[7 + 3 * NGPU_MAX + 2 * NGMU_MAX];
	uint32_t *g = msg + 5, *c;
	gpu_table_pick();
	const uint32_t words = 7 + 3 * NGPU + 2 * NGMU;     /* gpu-hyper: the active table's size */
	bzero(msg, sizeof(msg));
	msg[1] = 0;                     /* version */
	msg[2] = HFI_TABLE_GPU_PERF;
	msg[3] = NGPU;                  /* entry 0: GX, stride 3 */
	msg[4] = 3;
	for (unsigned i = 0; i < NGPU; i++) {
		uint32_t level = i ? gpu_opps[i - 1].level : 0, gxv, dep = 0xffffffffu;
		if (!arc_vote(level, gfx, ngfx, sec, nsec, &gxv)) {
			printf("[PUGPU]: gfx level %#x not in cmd-db\n", level);
			return false;
		}
		if (i) {
			unsigned j;
			for (j = 0; j < nmx && mx[j] < level; j++) {
			}
			if (j == nmx) {
				printf("[PUGPU]: mx level %#x not in cmd-db\n", level);
				return false;
			}
			dep = (0x3ffffu << 14) | (j << 8) | 0xff;   /* KGSL gen8 setup_gx_arc_votes: 0x3FFFF << 14 */
		}
		g[3 * i] = i ? gxv : 0;         /* KGSL setup_gx_arc_votes: the off level's vote is 0, whatever cmd-db says */
		g[3 * i + 1] = dep;
		g[3 * i + 2] = i ? gpu_opps[i - 1].hz / 1000 : 0;
	}
	c = g + 3 * NGPU;               /* entry 1: CX, stride 2 */
	c[0] = NGMU;
	c[1] = 2;
	for (unsigned i = 0; i < NGMU; i++) {
		uint32_t level = i ? gmu_opps[i - 1].level : 0, cxv;
		if (!arc_vote(level, cx, ncx, mx, nmx, &cxv)) {
			printf("[PUGPU]: cx level %#x not in cmd-db\n", level);
			return false;
		}
		c[2 + 2 * i] = cxv;
		c[3 + 2 * i] = i ? gmu_opps[i - 1].hz / 1000 : 0;
	}
	printf("[PUGPU]: perf table %u dwords: gx[1] %08x %08x %u, gx[%u] %08x %08x %u, cx[1] %08x %u, cx[%u] %08x %u\n",
	    (unsigned)words, g[3], g[4], g[5], (unsigned)NGPU - 1, g[3 * (NGPU - 1)],
	    g[3 * (NGPU - 1) + 1], g[3 * (NGPU - 1) + 2], c[4], c[5], (unsigned)NGMU - 1, c[2 + 2 * (NGMU - 1)],
	    c[3 + 2 * (NGMU - 1)]);
	gpu_step("HFI: perf table (MSG_TABLE)");
	bool ok = hfi_send(HFI_H2F_MSG_TABLE, msg, words);
	printf("[PUGPU]: HFI perf table %s\n", ok ? "ACKED" : "NOT ACKED");
	const uint32_t *log = (const uint32_t *)gmu_bufs[2].va;
	flush_dcache64((addr64_t)gmu_bufs[2].pa, 64, TRUE);
	printf("[PUGPU]: GMU log %08x %08x %08x %08x %08x %08x %08x %08x; ao_host_irq %08x\n", log[0], log[1],
	    log[2], log[3], log[4], log[5], log[6], log[7], gmu_rd(GMU_AO_HOST_INTR_STATUS));
	return ok;
}

/* ---- level 7: bandwidth table, CORE_FW_START, START ------------------------------------ */

#define HFI_H2F_MSG_BW_TABLE      3u
#define HFI_H2F_MSG_START         10u
#define HFI_H2F_MSG_CORE_FW_START 14u
#define BCM_CMD(commit, valid, x, y) \
	(((uint32_t)(commit) << 30) | ((uint32_t)(valid) << 29) | (((uint32_t)(x) & 0x3fff) << 14) | ((uint32_t)(y) & 0x3fff))

/* Phone DT qcom,kgsl-3d0 qcom,bus-table-ddr, KBps; the pwrlevels' qcom,bus-freq index it. */
static const uint32_t gpu_ddr_kbps[] = {
	0, 2136718, 5285156, 6074218, 6671875, 8171875, 10687500, 12449218, 14398437, 16500000, 18671875,
	20832031,
};
#define NBW (sizeof(gpu_ddr_kbps) / sizeof(gpu_ddr_kbps[0]))

/* a6xx_catalog.c a840 .bcms */
static const struct { const char *name; uint32_t buswidth; bool fixed; uint32_t perfmode; } a840_bcms[] = {
	{ "SH0", 16, false, 0 }, { "MC0", 4, false, 0 }, { "ACV", 0, true, 1u << 2 },
};
#define NBCM (sizeof(a840_bcms) / sizeof(a840_bcms[0]))
#define GPU_ACV_PERFMODE_KBPS 10687500u   /* gpu-hyper: bus level 6 */

static bool
gpu_level7(void)
{
	/* a6xx_hfi_msg_bw_table: header, bw_level_num, cnoc_cmds_num, ddr_cmds_num, cnoc_wait_bitmask,
	 * ddr_wait_bitmask, cnoc_cmds_addrs[6], cnoc_cmds_data[2][6], ddr_cmds_addrs[8], ddr_cmds_data[16][8] */
	static uint32_t bw[160];
	gpu_table_pick();
	uint32_t *cnoc_addrs = bw + 6, *cnoc_data = bw + 12, *ddr_addrs = bw + 24, *ddr_data = bw + 32;
	uint32_t unit[NBCM], width[NBCM], vcd[NBCM];
	bzero(bw, sizeof(bw));
	for (unsigned j = 0; j < NBCM; j++) {
		uint32_t addr, aux, len;
		if (cmddb_find(a840_bcms[j].name, &addr, &aux, &len) || len < 8) {
			printf("[PUGPU]: cmd-db %s missing\n", a840_bcms[j].name);
			return false;
		}
		/* struct bcm_db { le32 unit; le16 width; u8 vcd; u8 reserved; } */
		unit[j] = db16(aux) | ((uint32_t)db16(aux + 2) << 16);
		width[j] = db16(aux + 4);
		vcd[j] = db16(aux + 6) & 0xff;
		ddr_addrs[j] = addr;
	}
	for (unsigned i = 0; i < NBW; i++) {
		for (unsigned j = 0; j < NBCM; j++) {
			bool commit = j == NBCM - 1 || vcd[j] != vcd[j + 1];
			uint32_t v;
			if (!gpu_ddr_kbps[i]) {
				v = BCM_CMD(commit, 0, 0, 0);
			} else if (a840_bcms[j].fixed) {
				/* legacy: perfmode on every level; gpu-hyper (kgsl profile): only from GPU_ACV_PERFMODE_KBPS up, as ios-hyper
				 * bus_table_fill (APSL-2.0) and upstream a7xx/a8xx perfmode_bw */
				const bool pm = !(gpu_variant & GPU_VAR_ACV) || gpu_ddr_kbps[i] >= GPU_ACV_PERFMODE_KBPS;
				v = BCM_CMD(commit, 1, 0, pm ? a840_bcms[j].perfmode : 0);
			} else {
				uint64_t peak = (uint64_t)gpu_ddr_kbps[i] * width[j] / a840_bcms[j].buswidth;
				peak = peak * 1000 / unit[j];
				uint32_t vote = (uint32_t)MAX(1ull, MIN(peak, 0x3fffull));
				v = BCM_CMD(commit, 1, vote, vote);
			}
			ddr_data[8 * i + j] = v;
		}
	}
	gpu_top_bcms = MIN((uint32_t)NBCM, 8u);
	for (unsigned j = 0; j < gpu_top_bcms; j++) {
		gpu_top_bcm[j][0] = ddr_addrs[j];
		gpu_top_bcm[j][1] = ddr_data[8 * (NBW - 1) + j];
	}
	bw[1] = NBW;
	bw[3] = NBCM;
	for (unsigned j = 0; j < NBCM; j++) {
		if (ddr_data[j] & (1u << 30)) {
			bw[5] |= 1u << j;
		}
	}
	uint32_t cn0, aux, len;
	if (cmddb_find("CN0", &cn0, &aux, &len)) {
		printf("[PUGPU]: cmd-db CN0 missing\n");
		return false;
	}
	cnoc_addrs[0] = cn0;
	bw[2] = 1;
	cnoc_data[0] = BCM_CMD(1, 0, 0, 0);
	cnoc_data[6] = BCM_CMD(1, 1, 0, 1);
	bw[4] = 1;
	printf("[PUGPU]: bw table: %u levels, ddr %05x %05x %05x wait %x, level 1 %08x %08x %08x, level %u "
	    "%08x %08x %08x, cnoc %05x %08x/%08x\n", bw[1], ddr_addrs[0], ddr_addrs[1], ddr_addrs[2], bw[5],
	    ddr_data[8], ddr_data[9], ddr_data[10], (unsigned)NBW - 1, ddr_data[8 * (NBW - 1)],
	    ddr_data[8 * (NBW - 1) + 1], ddr_data[8 * (NBW - 1) + 2], cn0, cnoc_data[0], cnoc_data[6]);

	gpu_step("HFI: bandwidth table, CORE_FW_START, START");
	bool ok = hfi_send(HFI_H2F_MSG_BW_TABLE, bw, 160);
	printf("[PUGPU]: HFI bandwidth table %s\n", ok ? "ACKED" : "NOT ACKED");
	if (!ok) {
		return false;
	}
	gpu_acd_enable();
	gpu_bcl_enable();
	gpu_clx_enable();
	gpu_ifpc_enable();
	static uint32_t fw_start[2], start[1];
	fw_start[1] = 0;        /* handle */
	ok = hfi_send(HFI_H2F_MSG_CORE_FW_START, fw_start, 2);
	printf("[PUGPU]: HFI CORE_FW_START %s\n", ok ? "ACKED" : "NOT ACKED");
	if (!ok) {
		return false;
	}
	ok = hfi_send(HFI_H2F_MSG_START, start, 1);
	printf("[PUGPU]: HFI START %s; gfx_pwr_clk_status %08x rpmh_power_state %08x ao_host_irq %08x\n",
	    ok ? "ACKED" : "NOT ACKED", gmu_rd(0x1f7e8), gmu_rd(0x1f7e9), gmu_rd(GMU_AO_HOST_INTR_STATUS));
	return ok;
}

/* ---- level 8: GX on ------------------------------------------------------------------ */

#define HFI_H2F_MSG_GX_BW_PERF_VOTE 30u
#define GMU_PWR_CLK_STATUS        0x1f7e8u     /* A8XX GMUCX_GFX_PWR_CLK_STATUS */
#define RBBM_STATUS_A8XX          0x012u

/*
 * b10 (perf P8): the fixed level's DDR vote is the DT's bus-min of that level (wuji DT qcom,gpu-pwrlevels-1, speed bin 0xfc, in
 * gpu_opps order 160 .. 1200 MHz) instead of index 1 for every level: 500 MHz (pandora_gpu_perf=9) votes index 2, 5285156 KBps, where
 * index 1 (2136718 KBps) was under the DT's range for the level (bus-min 2, bus-freq 3, bus-max 5). The official boards (myron
 * MyronGpuPower.cpp, sheng gpuVote) vote the level's bus-freq (gpu_opp_bw[], 3 here); bus-min is the smaller step while the
 * starvation is unproven (P11's busy row and the SUBMIT split decide 3). Only the DDR vote changes: the GX level and corner do not.
 * pandora_gpu_bw still overrides; wuji-f 0x80000000 (WUJI_F_GPU_BW_LOW) goes back to index 1.
 */
#define WUJI_F_GPU_BW_LOW 0x80000000u
static uint32_t wuji_gov_top = 1;
static uint32_t gpu_gov_cap(uint32_t target);

/* Accept a ceiling in MHz. Missing or invalid arguments keep the 500 MHz baseline. */
static uint32_t
wuji_gpu_ceiling(uint32_t mhz)
{
	if (mhz < 160 || mhz > 1300) mhz = 500;
	uint32_t level = 1;
	while (level + 1 < NGPU && gpu_opps[level].hz <= mhz * 1000000u) ++level;
	return level;
}

static uint32_t
wuji_gpu_bandwidth(uint32_t level, uint32_t requested)
{
	const struct gpu_opp *opp = &gpu_opps[level - 1];
	return MIN((uint32_t)opp->bw_max, MAX((uint32_t)opp->bw_min, requested));
}

static uint32_t gpu_fixed_perf, gpu_fixed_bw;   /* the level-8 vote, for P11's row */
static uint32_t gpu_vote_at, gpu_vote_bw_at;   /* the last level and bus index the GMU took (split votes) */

/*
 * KGSL gen8_hwsched_dcvs_set: bw[31:16] is the AB vote, INVALID_AB_VALUE (0xffff) when there is none (adreno_gmu_bus_ab_quantize;
 * with gmu_ab an AB of 0 is never sent). Ours sent AB 0 on every vote. wuji-gpu-ab=0: the old AB 0.
 */
static uint32_t
gpu_ab_none(void)
{
	static int32_t on = -1;
	if (on < 0) {
		uint32_t v = 1;
		(void)PE_parse_boot_argn("wuji-gpu-ab", &v, sizeof(v));
		on = v != 0;
	}
	return on ? 0xffff0000u : 0u;
}

static bool
gpu_level8(void)
{
	bool ok;
	if (!gpu_regs) gpu_regs = ml_io_map(GPU_PA, 0x40000);
	vm_offset_t gpu = gpu_regs;
	if (!gpu) {
		printf("[PUGPU]: GPU window not mapped\n");
		return false;
	}
	gpu_step("GMU: interrupts, GX vote (pandora_gpu_perf / pandora_gpu_bw, lowest by default), OOB GPU_SET");
	/* a6xx_gmu_resume after a6xx_hfi_start: CM3 fault interrupt on, everything else masked */
	gmu_wr(GMU_GMU2HOST_INTR_CLR, ~0u);
	gmu_wr(GMU_GMU2HOST_INTR_MASK, ~(1u << 23));
	/* a6xx_gmu_set_initial_freq -> a6xx_hfi_set_freq */
	static uint32_t vote[4];
	/* 0196: boot-args pandora_gpu_perf (perf index 1..18 into gpu_opps, default 1 = 160 MHz) and
	 * pandora_gpu_bw (bw index 1..11 into gpu_ddr_kbps, default 1). bb22: frames of ~100 draws took
	 * 10-15 ms at the lowest level; there is no DCVS yet, the vote holds for the whole boot. */
	uint32_t perf = 1, bwi = 1;
	gpu_table_pick();
	const bool fixed = PE_parse_boot_argn("pandora_gpu_perf", &perf, sizeof(perf));
	perf = gpu_perf_from_legacy(perf);     /* gpu-hyper: legacy index (9 = 500 MHz) -> the active table */
	if (!PE_parse_boot_argn("pandora_gpu_bw", &bwi, sizeof(bwi))) {
		bwi = (gpu_wf & WUJI_F_GPU_BW_LOW) ? 1u : gpu_opps[perf - 1].bw_min;   /* b10 P8 */
	}
	if (!fixed && !gpu_legacy && (gpu_wf & WUJI_F_GPU_GOV)) {
		uint32_t mhz = 500;
		(void)PE_parse_boot_argn("wg-max", &mhz, sizeof(mhz));
		wuji_gov_top = wuji_gpu_ceiling(mhz);
		perf = gpu_gov_cap(MIN(wuji_gov_top, wuji_gpu_ceiling(222)));
		bwi = gpu_opps[perf - 1].bw;
		GPU_LOG("[PUGPU] Wuji native: start %u MHz, ceiling %u MHz, DT bandwidth bounds active\n",
		    gpu_opps[perf - 1].hz / 1000000u, gpu_opps[wuji_gov_top - 1].hz / 1000000u);
	}
	bwi = wuji_gpu_bandwidth(perf, bwi);
	gpu_fixed_perf = perf;
	gpu_fixed_bw = bwi;
	gpu_vote_at = perf;
	gpu_vote_bw_at = bwi;
	vote[1] = 1;            /* ack_type: blocking */
	vote[2] = perf;         /* perf index */
	vote[3] = bwi | gpu_ab_none();   /* bw index; AB none as KGSL */
	bool voted = hfi_send(HFI_H2F_MSG_GX_BW_PERF_VOTE, vote, 4);
	printf("[PUGPU]: HFI GX vote %u MHz, %u KBps %s; pwr_clk_status %08x intr info %08x\n",
	    gpu_opps[perf - 1].hz / 1000000, gpu_ddr_kbps[bwi], voted ? "ACKED" : "NOT ACKED",
	    gmu_rd(GMU_PWR_CLK_STATUS), gmu_rd(GMU_GMU2HOST_INTR_INFO));
	if (!voted) {
		return false;
	}
	/* a6xx_gmu_set_oob(GMU_OOB_GPU_SET), non-legacy bits, as a8xx hw_init starts */
	ok = gpu_oob_up();
	const uint32_t info = gmu_rd(GMU_GMU2HOST_INTR_INFO);
	printf("[PUGPU]: OOB GPU_SET %s (intr info %08x, pwr_clk_status %08x)\n", ok ? "acked" : "NOT ACKED",
	    info, gmu_rd(GMU_PWR_CLK_STATUS));
	if (!ok) {
		return false;
	}
	/* a8xx_gmu_gx_is_on */
	uint32_t st = gpu_poll(gpu_gmu, GMU_REG(GMU_PWR_CLK_STATUS), 3, 0, 100000, &ok);
	printf("[PUGPU]: GX %s: pwr_clk_status %08x rpmh_power_state %08x ao_host_irq %08x\n",
	    ok ? "ON" : "still off", st, gmu_rd(0x1f7e9), gmu_rd(GMU_AO_HOST_INTR_STATUS));
	if (ok) {
		gpu_step("GPU: RBBM_STATUS");
		printf("[PUGPU]: RBBM_STATUS %08x\n", gpu_rd(gpu, 4 * RBBM_STATUS_A8XX));
	}
	/* a6xx_gmu_clear_oob(GMU_OOB_GPU_SET) */
	gpu_oob_down();
	return voted && ok;
}

/* ---- level 9: the GPU's own SMMU context, ring, SQE, scratch ----------------------------- */

#define GPU_SID           0u           /* DT qcom,kgsl-iommu gfx3d_user iommus = <&kgsl_smmu 0x0 0x0> */
#define GPU_BANK          0u           /* arm-smmu-qcom gives the Adreno its context bank 0 */
#define GPU_ASID          2u
#define GPU_SLOT          3u

/* GPU addresses of the first command test; the SQE is the firmware without its first word
 * (adreno_fw_create_bo), mapped read-only and executable as Linux maps it. */
static struct gmu_buf gpu_bufs[] = {
	{ "ring", 0x00100000u, 0x8000u, ArmSmmu4KRead | ArmSmmu4KWrite, 0, 0 },
	{ "sqe", 0x00200000u, 0x20000u, ArmSmmu4KRead | ArmSmmu4KExecute, 0, 0 },
	{ "scratch", 0x00300000u, 0x1000u, ArmSmmu4KRead | ArmSmmu4KWrite, 0, 0 },
	{ "ib", 0x00400000u, 0x1000u, ArmSmmu4KRead | ArmSmmu4KWrite, 0, 0 },
};
#define GPU_NBUFS (sizeof(gpu_bufs) / sizeof(gpu_bufs[0]))

static bool
gpu_level9(void)
{
	uint64_t len = 0;
	uint8_t *sqe = gpu_fw_file("gen80200_sqe.fw", &len);
	if (!sqe) {
		return false;
	}
	if (len <= 4 || len - 4 > gpu_bufs[1].bytes) {
		printf("[PUGPU]: sqe size %llu does not fit\n", len);
		kfree_data(sqe, (vm_size_t)len);
		return false;
	}
	if (!gpu_alloc_bufs("GPU", gpu_bufs, GPU_NBUFS)) {
		kfree_data(sqe, (vm_size_t)len);
		return false;
	}
	memcpy((void *)gpu_bufs[1].va, sqe + 4, (size_t)(len - 4));
	clean_dcache64((addr64_t)gpu_bufs[1].pa, (unsigned)gpu_bufs[1].bytes, TRUE);
	uint32_t w[4];
	memcpy(w, sqe + 4, sizeof(w));
	printf("[PUGPU]: SQE %llu bytes loaded at iova %#llx: %08x %08x %08x %08x\n", len - 4, gpu_bufs[1].iova,
	    w[0], w[1], w[2], w[3]);
	kfree_data(sqe, (vm_size_t)len);
	return smmu_ctx_up("GPU", &gpu_smmu, gpu_bufs, GPU_NBUFS, GPU_BANK, GPU_ASID, GPU_SLOT, GPU_SID,
	    GPU_TABLE_PAGES, GPU_INPUT_BITS);
}

/* ---- level 10: the CP ------------------------------------------------------------------- */

/* A8XX GPU registers, dword offsets (a6xx.xml A8XX variants = gen8_reg.h) */
#define RBBM_GBIF_HALT            0x00au
#define RBBM_INT_0_STATUS         0x06au
#define RBBM_INT_CLEAR_CMD        0x061u
#define RBBM_INT_CP_CACHE_FLUSH_TS (1u << 20)  /* the ring timestamp event with its IRQ bit (gpu_submit) */
#define CP_RB_BASE                0x800u
#define CP_RB_CNTL                0x802u
#define CP_RB_RPTR_ADDR           0x804u
#define CP_RB_RPTR                0x806u
#define CP_RB_WPTR                0x807u
#define CP_RB_RPTR_ADDR_BV        0x808u
#define CP_RB_RPTR_BV             0x80au
#define CP_SQE_CNTL               0x815u
#define CP_SQE_INSTR_BASE         0x816u
#define CP_APERTURE_CNTL_HOST     0x81cu
#define CP_APRIV_CNTL_PIPE        0x84du
#define CP_HW_FAULT_STATUS_PIPE   0x8b3u
#define CP_INTERRUPT_STATUS_GLOBAL 0x8b5u
#define CP_INTERRUPT_STATUS_PIPE  0x8b7u
#define CP_SQE_STATUS_PIPE        0x8bbu
#define GBIF_HALT                 0x3c45u
#define RBBM_SECVID_TSB_TRUSTED_BASE 0xf800u
#define RBBM_SECVID_TSB_TRUSTED_SIZE 0xf802u
#define RBBM_SECVID_TSB_CNTL      0xf803u
#define GMU_AHB_FENCE_STATUS      0x23b13u
#define GMU_AO_GPU_CX_BUSY_STATUS 0x23b0cu

static uint32_t ring_wptr;

static uint32_t
gr(uint32_t dw)
{
	return gpu_rd(gpu_regs, 4 * dw);
}

static void
gw(uint32_t dw, uint32_t v)
{
	gpu_wr(gpu_regs, 4 * dw, v);
}

/* adreno_pm4: PKT7 header with the odd parity bits of a6xx_gpu PM4_PARITY. */
static uint32_t
pm4_parity(uint32_t v)
{
	return (0x9669u >> (0xf & (v ^ (v >> 4) ^ (v >> 8) ^ (v >> 12) ^ (v >> 16) ^ (v >> 20) ^ (v >> 24) ^
	    (v >> 28)))) & 1;
}

static uint32_t
pkt7(uint32_t op, uint32_t cnt)
{
	return 0x70000000u | cnt | (pm4_parity(cnt) << 15) | ((op & 0x7f) << 16) | (pm4_parity(op) << 23);
}

static void
ring_put(uint32_t v)
{
	((uint32_t *)gpu_bufs[0].va)[ring_wptr] = v;
	ring_wptr = (ring_wptr + 1) % (uint32_t)(gpu_bufs[0].bytes / 4);
}

/* a6xx_flush + fenced write: publish the ring, write WPTR, retry while the GMU fence drops it. */
static void
ring_kick(void)
{
	/* wuji: only the dwords put since the last kick (ring_put is the ring's only writer), not the whole ring each time. */
	static uint32_t kicked;
	if (ring_wptr >= kicked) {
		clean_dcache64((addr64_t)gpu_bufs[0].pa + 4ull * kicked, 4u * (ring_wptr - kicked), TRUE);
	} else {
		clean_dcache64((addr64_t)gpu_bufs[0].pa + 4ull * kicked, (unsigned)gpu_bufs[0].bytes - 4u * kicked, TRUE);
		clean_dcache64((addr64_t)gpu_bufs[0].pa, 4u * ring_wptr, TRUE);
	}
	kicked = ring_wptr;
	__asm__ volatile ("dsb sy" ::: "memory");
	unsigned tries = 0;
	do {
		gw(CP_RB_WPTR, ring_wptr);
		__asm__ volatile ("dsb sy" ::: "memory");
		if (!(gmu_rd(GMU_AHB_FENCE_STATUS) & 1)) {
			break;
		}
		delay(10);
	} while (++tries < (gpu_ifpc_live ? 2000u : 200u));
	{
		static uint32_t wptr_post_logs;
		if (gpu_ifpc_live ? tries > 100 : (!gpu_ready || tries != 0 || wptr_post_logs < 32u)) {
			if (gpu_ready && tries == 0) {
				wptr_post_logs++;
			}
			printf("[PUGPU]: WPTR %u written%s (fence status %08x)\n", ring_wptr, tries ? " after retries" : "",
			    gmu_rd(GMU_AHB_FENCE_STATUS));
		}
	}
}

/* Until the CP has read the ring up to WPTR and the GPU is idle (a8xx_idle), at most ms. */
static bool
ring_idle(unsigned ms)
{
	uint32_t rptr = 0, st = 0;
	for (unsigned t = 0; t < ms * 10; t++) {
		rptr = gr(CP_RB_RPTR);
		st = gr(RBBM_STATUS_A8XX);
		if (rptr == ring_wptr && !(st & ~1u)) {
			break;
		}
		delay(100);
	}
	flush_dcache64((addr64_t)gpu_bufs[2].pa, 0x200, TRUE);
	const uint32_t *scratch = (const uint32_t *)gpu_bufs[2].va;
	printf("[PUGPU]: rptr %u (copy %u, bv %u) wptr %u, rbbm_status %08x int %08x cx_busy %08x, "
	    "sqe status %08x cp int %08x\n", rptr, scratch[0x100 / 4], gr(CP_RB_RPTR_BV), ring_wptr, st,
	    gr(RBBM_INT_0_STATUS), gmu_rd(GMU_AO_GPU_CX_BUSY_STATUS), gr(CP_SQE_STATUS_PIPE),
	    gr(CP_INTERRUPT_STATUS_GLOBAL));
	return rptr == ring_wptr && !(st & ~1u);
}

static bool
gpu_level10(void)
{
	bool ok;
	if (!gpu_regs) gpu_regs = ml_io_map(GPU_PA, 0x40000);
	if (!gpu_regs) {
		printf("[PUGPU]: GPU registers not mapped\n");
		return false;
	}
	/* a6xx_gmu_set_oob(GMU_OOB_GPU_SET), held for the whole level */
	ok = gpu_oob_up();
	printf("[PUGPU]: OOB GPU_SET %s, pwr_clk_status %08x\n", ok ? "acked" : "NOT ACKED", gmu_rd(GMU_PWR_CLK_STATUS));
	if (!ok || (gmu_rd(GMU_PWR_CLK_STATUS) & 3)) {
		return false;
	}

	gpu_step("CP: hw_init registers, SQE start");
	gw(CP_APERTURE_CNTL_HOST, 0);
	if (!(gpu_pm() & WG_PM_IFPC)) gw(GBIF_HALT, 0);   /* IFPC: KGSL's BIT(3) from gpu_level5 stays */
	(void)gr(GBIF_HALT);
	gw(RBBM_GBIF_HALT, 0);
	(void)gr(RBBM_GBIF_HALT);
	gw(RBBM_SECVID_TSB_CNTL, 0);
	gw(RBBM_SECVID_TSB_TRUSTED_BASE, 0);
	gw(RBBM_SECVID_TSB_TRUSTED_BASE + 1, 0);
	gw(RBBM_SECVID_TSB_TRUSTED_SIZE, 0);
	/* Pipes BR 1, BV 2, AQE0 4, AQE1 5, DDE_BR 6, DDE_BV 7 (LPAC 3 skipped); BR adds CDREAD/CDWRITE. */
	static const uint32_t pipes[] = { 1, 2, 4, 5, 6, 7 };
	for (unsigned i = 0; i < sizeof(pipes) / sizeof(pipes[0]); i++) {
		gw(CP_APERTURE_CNTL_HOST, pipes[i] << 12);
		gw(CP_APRIV_CNTL_PIPE, pipes[i] == 1 ? 0x6f : 0x0f);
	}
	gw(CP_APERTURE_CNTL_HOST, 1u << 12);
	uint32_t apriv_br = gr(CP_APRIV_CNTL_PIPE);
	gw(CP_APERTURE_CNTL_HOST, 0);
	gw(CP_SQE_INSTR_BASE, (uint32_t)gpu_bufs[1].iova);
	gw(CP_SQE_INSTR_BASE + 1, 0);
	gw(CP_RB_BASE, (uint32_t)gpu_bufs[0].iova);
	gw(CP_RB_BASE + 1, 0);
	gw(CP_RB_CNTL, 0x20c);
	gw(CP_RB_RPTR_ADDR, (uint32_t)gpu_bufs[2].iova + 0x100);
	gw(CP_RB_RPTR_ADDR + 1, 0);
	gw(CP_RB_RPTR_ADDR_BV, (uint32_t)gpu_bufs[2].iova + 0x108);
	gw(CP_RB_RPTR_ADDR_BV + 1, 0);
	printf("[PUGPU]: CP regs: gbif halt %08x/%08x apriv br %08x sqe base %08x rb base %08x cntl %08x "
	    "rptr addr %08x/%08x\n", gr(GBIF_HALT), gr(RBBM_GBIF_HALT), apriv_br, gr(CP_SQE_INSTR_BASE),
	    gr(CP_RB_BASE), gr(CP_RB_CNTL), gr(CP_RB_RPTR_ADDR), gr(CP_RB_RPTR_ADDR_BV));
	gw(CP_SQE_CNTL, 1);
	delay(1000);
	printf("[PUGPU]: SQE started: sqe status %08x rbbm_status %08x cp int %08x pipe int %08x hw fault %08x\n",
	    gr(CP_SQE_STATUS_PIPE), gr(RBBM_STATUS_A8XX), gr(CP_INTERRUPT_STATUS_GLOBAL), gr(CP_INTERRUPT_STATUS_PIPE),
	    gr(CP_HW_FAULT_STATUS_PIPE));

	/* a8xx_cp_init */
	gpu_step("CP: CP_THREAD_CONTROL + CP_ME_INIT");
	ring_wptr = 0;
	ring_put(pkt7(0x17, 1));                /* CP_THREAD_CONTROL */
	ring_put(0x08000000);                   /* concurrent binning off */
	ring_put(pkt7(0x48, 7));                /* CP_ME_INIT */
	ring_put(0x0000014b);                   /* feature mask */
	ring_put(0x00000003);                   /* multiple hardware contexts */
	ring_put(0x20000000);                   /* error detection */
	ring_put(0x00000002);                   /* operation mode */
	ring_put((uint32_t)gpu_bufs[2].iova + 0x800);   /* power-up list (zeroed) */
	ring_put(0);
	ring_put(0x80000000);                   /* triplet list format */
	printf("[PUGPU]: ring %08x %08x %08x %08x ...\n", ((uint32_t *)gpu_bufs[0].va)[0],
	    ((uint32_t *)gpu_bufs[0].va)[1], ((uint32_t *)gpu_bufs[0].va)[2], ((uint32_t *)gpu_bufs[0].va)[3]);
	ring_kick();
	bool init = ring_idle(1000);
	printf("[PUGPU]: CP_ME_INIT %s\n", init ? "DONE (CP idle at WPTR)" : "NOT DONE");

	if (init) {
		gpu_step("CP: CP_MEM_WRITE while secure");
		ring_put(pkt7(0x3d, 3));        /* CP_MEM_WRITE */
		ring_put((uint32_t)gpu_bufs[2].iova);
		ring_put(0);
		ring_put(0xc0ffee00);
		ring_put(pkt7(0x12, 0));        /* CP_WAIT_MEM_WRITES */
		ring_kick();
		bool idle = ring_idle(1000);
		flush_dcache64((addr64_t)gpu_bufs[2].pa, 64, TRUE);
		printf("[PUGPU]: CP_MEM_WRITE (secure) %s: scratch[0] = %08x\n", idle ? "consumed" : "NOT consumed",
		    ((const uint32_t *)gpu_bufs[2].va)[0]);
	}
	/* a6xx_gmu_clear_oob(GMU_OOB_GPU_SET) */
	gpu_oob_down();
	return init;
}

/* ---- level 11: zap shader, out of secure mode ---------------------------------------------- */

#define GPU_ZAP_PAS       13u
#define GPU_ZAP_PA        0x9959a000ull     /* phone DT gpu_microcode_region, no-map */
#define GPU_ZAP_SIZE      0x2000ull

static bool gpu_zap_ok;
static bool gpu_zap_missing;

struct pg_elf32_phdr {
	uint32_t p_type, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_flags, p_align;
};

static bool
pg_mdt_loadable(const struct pg_elf32_phdr *ph)
{
	uint32_t mdt_type = (ph->p_flags >> 24) & 7u;
	return ph->p_type == 1u && mdt_type != 2u && ph->p_memsz != 0;
}

static int
pandora_pas_load_auth(const char *file, unsigned pas, uint64_t mem_pa, uint64_t mem_size)
{
	uint64_t fsize = 0;
	const unsigned char *blob = gpu_fw_lookup_embedded(file, &fsize);
	if (!blob || fsize < 52u || fsize > 0x10000u) {
		gpu_zap_missing = true;
		return ENOENT;
	}
	uint32_t phoff = 0, phnum = 0;
	memcpy(&phoff, blob + 28, 4);
	phnum = (uint32_t)blob[44] | ((uint32_t)blob[45] << 8);
	if (memcmp(blob, "\177ELF", 4) || blob[4] != 1 || phnum < 2 || phnum > 128 ||
	    phoff + phnum * sizeof(struct pg_elf32_phdr) > fsize) {
		return EINVAL;
	}
	const struct pg_elf32_phdr *ph = (const struct pg_elf32_phdr *)(const void *)(blob + phoff);
	unsigned hash = 0;
	uint64_t min = ~0ull, max = 0;
	bool reloc = false;
	for (unsigned i = 0; i < phnum; i++) {
		if (!hash && i && ((ph[i].p_flags >> 24) & 7u) == 2u) {
			hash = i;
		}
		if (!pg_mdt_loadable(&ph[i])) {
			continue;
		}
		reloc |= (ph[i].p_flags & (1u << 27)) != 0;
		min = MIN(min, (uint64_t)ph[i].p_paddr);
		max = MAX(max, ((uint64_t)ph[i].p_paddr + ph[i].p_memsz + 0xfff) & ~0xfffull);
	}
	if (!hash || ph[0].p_type == 1u || min == ~0ull || max - min > mem_size) {
		return EINVAL;
	}
	uint32_t ehdr_size = ph[0].p_filesz, hash_size = ph[hash].p_filesz;
	uint64_t md_size = ((uint64_t)ehdr_size + hash_size + 0xfff) & ~0xfffull;
	uint64_t md_pa = 0;
	gpu_step("zap: metadata buffer");   /* wuji (apfs-49: hung inside the zap load): checkpoints */
	vm_offset_t md = gpu_contig(md_size, &md_pa);
	if (!md) {
		return ENOMEM;
	}
	if ((uint64_t)ehdr_size > fsize || (uint64_t)ph[hash].p_offset + hash_size > fsize) {
		return EINVAL;
	}
	memcpy((void *)md, blob, ehdr_size);
	memcpy((void *)(md + ehdr_size), blob + ph[hash].p_offset, hash_size);
	flush_dcache64((addr64_t)md_pa, (unsigned)round_page((vm_size_t)md_size), TRUE);
	struct pg_scm_res r;
	printf("[PUGPU]: ZAP ELF bytes %llu, load bytes %#llx, reserved bytes %#llx\n",
	    fsize, max - min, mem_size);
	gpu_step("zap: SCM PAS init_image");
	pg_scm_smc(PG_SCM_FN(2, 1), PG_SCM_ARGS(2) | (PG_SCM_RW << 6), pas, md_pa, 0, 0, &r);
	printf("[PUGPU]: ZAP PAS init_image a0=%#llx a1=%#llx\n", r.a0, r.a1);
	if (r.a0 || r.a1) {
		return EIO;
	}
	if (reloc) {
		gpu_step("zap: SCM PAS mem_setup");
		pg_scm_smc(PG_SCM_FN(2, 2), PG_SCM_ARGS(3), pas, mem_pa, max - min, 0, &r);
		printf("[PUGPU]: ZAP PAS mem_setup a0=%#llx a1=%#llx\n", r.a0, r.a1);
		if (r.a0 || r.a1) {
			return EIO;
		}
	}
	gpu_step("zap: map the microcode region and copy the segments");
	/* wuji (apfs-50..52): a write-combined mapping of this carveout hangs the core on the first memcpy, while aligned
	 * 32-bit loads and stores through a device mapping work (the hypervisor maps it as Device at stage 2, where
	 * memcpy's unaligned accesses and bzero's DC ZVA fault). The image is laid out in an ordinary buffer and stored
	 * word by word. */
	vm_size_t region = (vm_size_t)((mem_size + 0xfff) & ~0xfffull);
	uint8_t *stage = kalloc_data(region, Z_WAITOK | Z_ZERO);
	if (!stage) {
		return ENOMEM;
	}
	vm_offset_t mem = (vm_offset_t)stage;
	gpu_step("zap: laying out the segments");
	uint64_t reloc_base = reloc ? min : mem_pa;
	int err = 0;
	for (unsigned i = 0; i < phnum; i++) {
		if (!pg_mdt_loadable(&ph[i])) {
			continue;
		}
		uint64_t off = (uint64_t)ph[i].p_paddr - reloc_base;
		if ((int64_t)off < 0 || off + ph[i].p_memsz > mem_size || ph[i].p_filesz > ph[i].p_memsz ||
		    (uint64_t)ph[i].p_offset + ph[i].p_filesz > fsize) {
			err = EINVAL;
			break;
		}
		if (ph[i].p_filesz) {
			memcpy((void *)(mem + off), blob + ph[i].p_offset, ph[i].p_filesz);
		}
		if (ph[i].p_memsz > ph[i].p_filesz) {
			bzero((void *)(mem + off + ph[i].p_filesz), ph[i].p_memsz - ph[i].p_filesz);
		}
	}
	if (!err) {
		vm_offset_t dev = ml_io_map((vm_offset_t)mem_pa, region);
		if (!dev) {
			err = ENOMEM;
		} else {
			volatile uint32_t *dst = (volatile uint32_t *)dev;
			const uint32_t *src = (const uint32_t *)(const void *)stage;
			for (vm_size_t w = 0; w < region / 4; w++) {
				dst[w] = src[w];
			}
			__asm__ volatile ("dsb sy" ::: "memory");
			gpu_step("zap: segments stored");
		}
	}
	kfree_data(stage, region);
	if (err) {
		return err;
	}
	gpu_step("zap: SCM PAS auth_and_reset");
	pg_scm_smc(PG_SCM_FN(2, 5), PG_SCM_ARGS(1), pas, 0, 0, 0, &r);
	printf("[PUGPU]: ZAP PAS auth_and_reset a0=%#llx a1=%#llx\n", r.a0, r.a1);
	return (r.a0 || r.a1) ? EIO : 0;
}

static bool
gpu_level11(void)
{
	bool ok;
	ok = gpu_oob_up();
	if (!ok) {
		printf("[PUGPU]: OOB GPU_SET NOT ACKED\n");
		return false;
	}
	gpu_step("zap shader: PAS 13 load and auth");
	int err = pandora_pas_load_auth("gen80200_zap.mbn", GPU_ZAP_PAS, GPU_ZAP_PA, GPU_ZAP_SIZE);
	printf("[PUGPU]: zap shader (PAS %u at %#llx) -> %d\n", GPU_ZAP_PAS, GPU_ZAP_PA, err);
	bool secure_off = false, wrote = false;
	if (!err) {
		gpu_step("CP: CP_SET_SECURE_MODE 0, CP_MEM_WRITE");
		ring_put(pkt7(0x66, 1));                /* CP_SET_SECURE_MODE */
		ring_put(0);
		ring_kick();
		secure_off = ring_idle(1000);
		printf("[PUGPU]: CP_SET_SECURE_MODE 0 %s\n", secure_off ? "consumed" : "NOT consumed");
		if (secure_off) {
			ring_put(pkt7(0x3d, 3));        /* CP_MEM_WRITE */
			ring_put((uint32_t)gpu_bufs[2].iova + 4);
			ring_put(0);
			ring_put(0x5ec0ff00);
			ring_put(pkt7(0x12, 0));        /* CP_WAIT_MEM_WRITES */
			ring_kick();
			bool idle = ring_idle(1000);
			flush_dcache64((addr64_t)gpu_bufs[2].pa, 64, TRUE);
			uint32_t v = ((const uint32_t *)gpu_bufs[2].va)[1];
			wrote = idle && v == 0x5ec0ff00;
			printf("[PUGPU]: CP_MEM_WRITE (non-secure) %s: scratch[1] = %08x\n",
			    idle ? "consumed" : "NOT consumed", v);
		}
	}
	gpu_oob_down();
	gpu_zap_ok = secure_off && wrote;
	return gpu_zap_ok;
}

/* ---- level 12: an indirect buffer ------------------------------------------------------------ */

#define CP_IB1_BASE_PIPE          0x900u
#define CP_IB1_REM_SIZE_PIPE      0x902u
#define CP_IB1_INIT_SIZE_PIPE     0x903u
#define CP_IB2_BASE_PIPE          0x904u
#define CP_IB2_REM_SIZE_PIPE      0x906u
#define CP_IB2_INIT_SIZE_PIPE     0x907u
#define CP_IB3_BASE_PIPE          0x908u

static bool
gpu_level12(void)
{
	bool ok;
	ok = gpu_oob_up();
	if (!ok) {
		printf("[PUGPU]: OOB GPU_SET NOT ACKED\n");
		return false;
	}
	gpu_step("CP: CP_INDIRECT_BUFFER with a CP_MEM_WRITE inside");
	uint32_t *ib = (uint32_t *)gpu_bufs[3].va;
	ib[0] = pkt7(0x3d, 3);                  /* CP_MEM_WRITE */
	ib[1] = (uint32_t)gpu_bufs[2].iova + 8;
	ib[2] = 0;
	ib[3] = 0x1b000012;
	clean_dcache64((addr64_t)gpu_bufs[3].pa, 64, TRUE);
	ring_put(pkt7(0x3f, 3));                /* CP_INDIRECT_BUFFER */
	ring_put((uint32_t)gpu_bufs[3].iova);
	ring_put(0);
	ring_put(4);                            /* size in dwords */
	ring_put(pkt7(0x12, 0));                /* CP_WAIT_MEM_WRITES */
	ring_kick();
	bool idle = ring_idle(1000);
	flush_dcache64((addr64_t)gpu_bufs[2].pa, 64, TRUE);
	uint32_t v = ((const uint32_t *)gpu_bufs[2].va)[2];
	printf("[PUGPU]: CP_INDIRECT_BUFFER %s: scratch[2] = %08x\n", idle ? "consumed" : "NOT consumed", v);
	/* What the CP kept of the IB, per pipe (BR 1, BV 2) through the host aperture. */
	for (uint32_t pipe = 1; pipe <= 2; pipe++) {
		gw(CP_APERTURE_CNTL_HOST, pipe << 12);
		printf("[PUGPU]: %s IB1 base %08x%08x rem %08x init %08x\n", pipe == 1 ? "BR" : "BV",
		    gr(CP_IB1_BASE_PIPE + 1), gr(CP_IB1_BASE_PIPE), gr(CP_IB1_REM_SIZE_PIPE),
		    gr(CP_IB1_INIT_SIZE_PIPE));
	}
	gw(CP_APERTURE_CNTL_HOST, 0);
	gpu_oob_down();
	return idle && v == 0x1b000012;
}

/* ---- level 13: buffer pool, later GPU mappings, a framed submission --------------------------- */

/* Map [iova, iova + bytes) to pa in a live context's tables, 4K leaves in the ArmSmmu4K format
 * (normal non-cacheable, outer shareable, as NativeAdreno maps user buffers), table pages taken
 * from the rest of the context's pool. Refuses pages already mapped.
 *
 * 0224: TLB maintenance as Linux's arm-smmu driver with io-pgtable-arm does it. A map only fills
 * leaves and table entries that were empty, and the SMMU caches no entry that faults, so a map
 * invalidates nothing (arm-smmu has no iotlb_sync_map); its table writes are cleaned to memory
 * and a dsb orders them before the GPU may walk them. An unmap invalidates each page it cleared
 * by VA and ASID, leaf only (CB_TLBIVAL, arm_smmu_tlb_add_page_s1), then waits once for TLBSYNC
 * (arm_smmu_tlb_sync_context); past SMMU_TLBI_PAGES pages the whole ASID instead (TLBIASID,
 * arm_smmu_tlb_inv_context_s1). Before, each map and unmap took ArmSmmu4KInvalidateAllOwnedContext:
 * TLBIALL with the bank's registers read back before and after (about 26 SMMU reads; r2k: read32
 * under it was 29% of backboardd's kernel samples). Written leaves are cleaned a run at a time, and
 * a run of pages in one 2 MiB block walks the tables once. Boot-arg pandora_smmu_legacy=1 keeps the
 * earlier TLB maintenance, to measure the two under the same load. */
static bool
smmu_map_pages(struct smmu_ctx *c, uint64_t iova, uint64_t pa, const uint64_t *pages, uint64_t bytes,
    unsigned perm);
static bool smmu_unmap(struct smmu_ctx *c, uint64_t iova, uint64_t bytes);

#define SMMU_TLBI_PAGES   512u      /* Linux arm-smmu-v3's CMDQ_MAX_TLBI_OPS: more pages, the whole ASID */
#define SMMU_CB_TLBSTATUS 0x7f4u
_Static_assert(SMMU_TLBI_PAGES == ArmSmmu4KTlbPageLimit, "the kit's per-page limit");

/* Table entries [lo, hi) (physical, within one page) to memory, for the SMMU's non-coherent walk. */
static void
smmu_clean_run(uint64_t lo, uint64_t hi)
{
	if (hi > lo) {
		clean_dcache64((addr64_t)lo, (unsigned)(hi - lo), TRUE);
	}
}

static int smmu_legacy = -1;            /* boot-arg pandora_smmu_legacy, read on first use */

static bool
smmu_legacy_on(void)
{
	if (smmu_legacy < 0) {
		int v = 0;
		(void)PE_parse_boot_argn("pandora_smmu_legacy", &v, sizeof(v));
		smmu_legacy = v != 0;
		printf("[PUGPU]: SMMU TLB maintenance %s\n", smmu_legacy ? "as before 0224 (legacy)" :
		    "as Linux arm-smmu (0224)");
	}
	return smmu_legacy;
}

/* Before 0224: TLBIALL with the bank read back before and after. */
static bool
smmu_tlb_legacy(struct smmu_ctx *c)
{
	ArmSmmu4KProgramResult r;
	ArmSmmu4KStatus st = ArmSmmu4KInvalidateAllOwnedContext(&smmu_io, c->bank, &c->ctx, 1000, &r);
	if (st != ArmSmmu4KSuccess) {
		printf("[PUGPU]: TLB invalidate for bank %u: status %d\n", c->bank, st);
	}
	return st == ArmSmmu4KSuccess;
}

/* Invalidate [iova, iova + bytes) of context C in the SMMU's TLB and wait for it. */
static bool
smmu_tlb_inv(struct smmu_ctx *c, uint64_t iova, uint64_t bytes)
{
	const uint64_t pages = bytes >> 12;
	ArmSmmu4KProgramResult r;
	if (smmu_legacy_on()) {
		return smmu_tlb_legacy(c);
	}
	if (pages > SMMU_TLBI_PAGES) {
		ArmSmmu4KStatus st = ArmSmmu4KSyncContextTlb(&smmu_io, c->cb, c->ctx.asid, 0, 1000, &r);
		if (st != ArmSmmu4KSuccess) {   /* wuji: once more with a longer (still bounded) poll before giving up */
			st = ArmSmmu4KSyncContextTlb(&smmu_io, c->cb, c->ctx.asid, 0, 100000, &r);
		}
		if (st != ArmSmmu4KSuccess) {
			printf("[PUGPU]: TLB invalidate (ASID %u) for bank %u: status %d\n", c->ctx.asid, c->bank, st);
		}
		return st == ArmSmmu4KSuccess;
	}
	/* The kit's TLBIVAL of each page for the ASID, TLBSYNC and 1000 quick looks at TLBSTATUS (SMMU_TLBI_PAGES is its
	 * ArmSmmu4KTlbPageLimit). */
	if (!pages) {
		return true;
	}
	const ArmSmmu4KRange range = { iova & ~0xfffull, 0, pages << 12, 0, 0, 0 };
	ArmSmmu4KStatus st = ArmSmmu4KSyncContextTlbPages(&smmu_io, c->cb, c->ctx.asid, &range, 1, 1000, &r);
	if (st == ArmSmmu4KSuccess) {
		return true;
	}
	if (st != ArmSmmu4KTimeout) {
		printf("[PUGPU]: TLB invalidate (ASID %u) for bank %u: status %d\n", c->ctx.asid, c->bank, st);
		return false;
	}
	/* wuji: a sync still running after the quick looks: up to about 10 ms more at 1 us a look before the caller keeps the memory. */
	for (unsigned i = 0; i < 10000; i++) {
		uint32_t status = 1;
		if (smmu_io.read32(smmu_io.cookie, c->cb + SMMU_CB_TLBSTATUS, &status) == 0 && !(status & 1)) {
			(void)smmu_io.barrier(smmu_io.cookie);
			return true;
		}
		delay(1);
	}
	printf("[PUGPU]: TLB sync for bank %u did not finish (%llu pages at %#llx)\n", c->bank, pages, iova);
	return false;
}

static bool
smmu_map(struct smmu_ctx *c, uint64_t iova, uint64_t pa, uint64_t bytes, unsigned perm)
{
	return smmu_map_pages(c, iova, pa, NULL, bytes, perm);
}

/* PAGES, when given, holds the physical address of each 4K page (an imported buffer, patch 0187);
 * otherwise the range is PA onwards. A failure takes back the leaves this call wrote. */
/* wuji: an extra smmu_map_pages permission bit. User buffers under IO coherence (NativeAdrenoParamsOwnedCoherent, which the
 * official metal2vulkan runtime's floor requires as a HOST_VISIBLE|HOST_COHERENT|HOST_CACHED memory type): MAIR index 1
 * (write-back, write-allocate) and inner shareable, as the official NativeAdrenoVm coherentMapping; the wuji DT's kgsl-smmu is
 * dma-coherent. Everything else keeps index 0 (non-cacheable) outer shareable. */
#define GPU_MAP_COHERENT 0x100u
static uint32_t gpu_coherent = 1;   /* boot-arg wuji-gpu-coherent=0 turns it off */
/* wuji: writable imports in RAM coherent too (the official gpu-import-rw-coherent, which this kernel has on by default). The
 * official driver otherwise cleans every non-coherent import's CPU lines at each submission (NativeAdrenoVm::publishMapped);
 * this kernel does not, and the plugin no longer does it either, so the layers apps draw with the CPU reached the GPU as zeros
 * (apfs-62: the whole composed frame black). Imports outside RAM (the display's scanout, a no-map carve-out) stay
 * non-cacheable. Boot-arg wuji-gpu-import-rw-coherent=0 turns it off. */
static uint32_t gpu_import_rw_coherent = 1;
/* wuji: whether the GPU tables use the coherent attributes at all (boot-arg wuji-gpu-hwcoh=1). Off: apfs-68's swaptest read
 * zeros in every region, device and host memory alike, with every user buffer mapped write-back inner shareable; on this
 * board (Gunyah) the GPU does not snoop the CPU's caches. OwnedCoherent is still offered (the runtime's floor); the CPU view of
 * pool buffers is then write-combined (the user client) and imports are cleaned and invalidated at each submission
 * (gpu_flush_all), as the official publishMapped does for non-coherent mappings. */
static uint32_t gpu_hw_coherent = 0;
extern boolean_t pmap_valid_address(uint64_t addr);
/* The display's scanout (set by the user client when it hands the scanout out): never coherent, whatever the pmap says. */
static uint64_t gpu_nc_lo, gpu_nc_hi;
void pandora_gpu_set_noncoherent(uint64_t pa, uint64_t bytes);
void
pandora_gpu_set_noncoherent(uint64_t pa, uint64_t bytes)
{
	gpu_nc_lo = pa;
	gpu_nc_hi = pa + bytes;
}
uint32_t pandora_gpu_coherent(void);
uint32_t
pandora_gpu_coherent(void)
{
	return gpu_coherent;
}

static bool
smmu_map_pages(struct smmu_ctx *c, uint64_t iova, uint64_t pa, const uint64_t *pages, uint64_t bytes,
    unsigned perm)
{
	uint64_t pool = c->tables.root_physical, attr = (1u << 11) | (1u << 10) | 3 | (2u << 8);
	if (perm & GPU_MAP_COHERENT) {
		attr = (attr & ~(3ull << 8)) | (3u << 8) | (1u << 2);
	}
	unsigned in = c->tcfg.input_bits, start = c->tables.start_level;
	/* wuji: no iova + bytes (it can wrap past the input range's check) */
	if (((iova | pa | bytes) & 0xfff) || !bytes || iova >= (1ull << in) || bytes > (1ull << in) - iova ||
	    !(perm & ArmSmmu4KRead)) {
		return false;
	}
	if (!(perm & ArmSmmu4KExecute)) {
		attr |= 3ull << 53;
	}
	attr |= 1u << 6;                        /* unprivileged, as Build's default */
	if (!(perm & ArmSmmu4KWrite)) {
		attr |= 1u << 7;
	}
	uint64_t *t = NULL, block = UINT64_MAX;  /* the leaf table of the 2 MiB block being filled */
	uint64_t run = 0, run_end = 0;          /* leaves written, not yet cleaned (physical) */
	for (uint64_t off = 0; off < bytes; off += 0x1000) {
		uint64_t va = iova + off, page = pages ? pages[off >> 12] : pa + off;
		bool ok = (page & 0xfff) == 0;
		if (ok && (va >> 21) != block) {
			t = (uint64_t *)c->tva;          /* root page */
			for (unsigned level = start; level < 3 && ok; level++) {
				unsigned shift = 39 - 9 * level, width = level == start ? in - shift : 9;
				uint64_t *e = &t[(va >> shift) & ((1u << width) - 1)];
				if (!*e) {
					if (c->tnext >= c->tpages) {
						printf("[PUGPU]: SMMU table pool full at iova %#llx\n", va);
						ok = false;
						break;
					}
					*e = (pool + 0x1000ull * c->tnext++) | 3;
					clean_dcache64((addr64_t)(pool + ((vm_offset_t)e - c->tva)), 8, TRUE);
				}
				t = (uint64_t *)(c->tva + ((*e & 0xfffffffff000ull) - pool));
			}
			block = ok ? va >> 21 : UINT64_MAX;
		}
		uint64_t *leaf = ok ? &t[(va >> 12) & 511] : NULL;
		if (leaf && *leaf) {
			printf("[PUGPU]: iova %#llx already mapped (%#llx)\n", va, *leaf);
			ok = false;
		}
		if (!ok) {
			smmu_clean_run(run, run_end);
			if (off) {
				(void)smmu_unmap(c, iova, off);
			}
			return false;
		}
		*leaf = page | attr;
		const uint64_t lpa = pool + ((vm_offset_t)leaf - c->tva);
		if (lpa != run_end || (lpa & 0xfff) == 0) {
			smmu_clean_run(run, run_end);
			run = lpa;
		}
		run_end = lpa + 8;
	}
	smmu_clean_run(run, run_end);
	__asm__ volatile ("dsb sy" ::: "memory");
	return !smmu_legacy_on() || smmu_tlb_legacy(c);
}

/* The buffer pool: physically contiguous, 1 GiB asked (myron: big, before anything else runs),
 * halved down to 16 MiB as NativeAdreno's GpuContext does when the allocator refuses. */
#define GPU_POOL_WANT     (1024ull << 20)
#define GPU_POOL_MIN      (16ull << 20)
static vm_offset_t gpu_pool_va;
static uint64_t gpu_pool_pa, gpu_pool_bytes;
static bool gpu_pool_carved;    /* RAM the loader kept from XNU (ADT pandora-gpu-pool), mapped write-combined */
#define GPU_POOL_EXTENTS  4096u
static uint64_t *gpu_ext_off, *gpu_ext_len;   /* wuji: allocated by pandora_gpu_init (see gpu_bos) */
static unsigned gpu_next;

/*
 * Clean (and with INVAL also invalidate) the CPU caches over pool bytes [off, off + len). Nothing
 * to do for the carved pool: its only kernel mapping is write-combined (no cache lines), and its
 * pages are outside the physical aperture that the by-address cache operations go through.
 */
static void
gpu_pool_sync(uint64_t off, uint64_t len, bool inval)
{
	if (gpu_pool_carved) {
		__asm__ volatile ("dsb sy" ::: "memory");
	} else if (inval) {
		flush_dcache64((addr64_t)(gpu_pool_pa + off), (unsigned)len, TRUE);
	} else {
		clean_dcache64((addr64_t)(gpu_pool_pa + off), (unsigned)len, TRUE);
	}
}

/* A kernel view of pool bytes [off, off + len): the kernel-memory pool's own mapping, or for the
 * carved pool a write-combined window mapped now; give it back with gpu_pool_unmap. */
#define GPU_POOL_WINDOW   (4ull << 20)
static vm_offset_t
gpu_pool_map(uint64_t off, uint64_t len)
{
	if (!gpu_pool_carved) {
		return gpu_pool_va + (vm_offset_t)off;
	}
	/* The removable kind: ml_io_map_wcomb's io_submap entries are permanent and merge with their
	 * neighbours, so ml_io_unmap on them panics (pgpu3 log, vm_map_delete of a permanent entry). */
	uint64_t lead = off & 0xfff;
	vm_offset_t va = ml_io_map_unmappable((vm_offset_t)(gpu_pool_pa + off - lead),
	    (vm_size_t)((lead + len + 0xfff) & ~0xfffull), VM_WIMG_WCOMB);
	return va ? va + (vm_offset_t)lead : 0;
}

static void
gpu_pool_unmap(vm_offset_t va, uint64_t off, uint64_t len)
{
	if (gpu_pool_carved && va) {
		uint64_t lead = off & 0xfff;
		ml_io_unmap(va - (vm_offset_t)lead, (vm_size_t)((lead + len + 0xfff) & ~0xfffull));
	}
}

/* Zero pool bytes [off, off + len), a window at a time for the carved pool. */
static void
gpu_pool_zero(uint64_t off, uint64_t len)
{
	for (uint64_t at = 0; at < len; at += GPU_POOL_WINDOW) {
		uint64_t n = MIN(GPU_POOL_WINDOW, len - at);
		vm_offset_t va = gpu_pool_map(off + at, n);
		if (va) {
			bzero((void *)va, (size_t)n);
			gpu_pool_unmap(va, off + at, n);
		}
	}
	gpu_pool_sync(off, len, true);
}

static void
gpu_pool_ready(uint64_t bytes)
{
	gpu_pool_bytes = bytes;
	gpu_ext_off[0] = 0;
	gpu_ext_len[0] = bytes;
	gpu_next = 1;
	printf("[PUGPU]: buffer pool at pa %#llx, %llu MiB%s\n", gpu_pool_pa, bytes >> 20,
	    gpu_pool_carved ? " (carved by the loader, write-combined)" : "");
}

/*
 * The pool. Preferably the RAM the loader carved off (mkadt_pandora.py --gpu-pool): pages XNU
 * never manages, so the user client's physical-address views of them are plain (IOKit warns
 * about such views of managed pages). Otherwise kernel memory, as before.
 */
static bool
gpu_pool_reserve(void)
{
	DTEntry chosen;
	const uint64_t *carve;
	unsigned int size;
	if (SecureDTLookupEntry(NULL, "/chosen", &chosen) == kSuccess &&
	    SecureDTGetProperty(chosen, "pandora-gpu-pool", (void const **)&carve, &size) == kSuccess &&
	    size == 16 && carve[1]) {
		/* Not mapped as a whole: io_map has no 1 GiB of kernel addresses and panics
		 * (pgpu2 log, kmem_alloc 1073741824 failed); gpu_pool_map maps windows instead. */
		gpu_pool_pa = carve[0];
		gpu_pool_carved = true;
		gpu_pool_ready(carve[1]);
		return true;
	}
	uint32_t pool_mb = 1024u;
	(void)PE_parse_boot_argn("pudding_gpu_pool_mb", &pool_mb, sizeof(pool_mb));
	if (pool_mb < 16u) pool_mb = 16u;
	if (pool_mb > 1024u) pool_mb = 1024u;
	for (uint64_t want = (uint64_t)pool_mb << 20; want >= GPU_POOL_MIN; want /= 2) {
		uint64_t t0 = mach_absolute_time(), ns;
		gpu_pool_va = gpu_contig(want, &gpu_pool_pa);
		absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
		printf("[PUGPU]: buffer pool %llu MiB: %s (%llu ms)\n", want >> 20,
		    gpu_pool_va ? "reserved" : "refused", ns / 1000000);
		if (gpu_pool_va) {
			gpu_pool_ready(want);
			return true;
		}
	}
	return false;
}

/* Best fit over a sorted list of free extents (pool offsets), merged on release, as
 * NativeAdrenoMemory does; ALIGN is a power of two, applied to the physical address. Returns the
 * pool offset or ~0. */
static uint64_t
gpu_pool_alloc(uint64_t bytes, uint64_t align)
{
	unsigned best = GPU_POOL_EXTENTS;
	uint64_t best_at = 0;
	for (unsigned i = 0; i < gpu_next; i++) {
		uint64_t at = ((gpu_pool_pa + gpu_ext_off[i] + align - 1) & ~(align - 1)) - gpu_pool_pa;
		if (at + bytes <= gpu_ext_off[i] + gpu_ext_len[i] &&
		    (best == GPU_POOL_EXTENTS || gpu_ext_len[i] < gpu_ext_len[best])) {
			best = i;
			best_at = at;
		}
	}
	if (best == GPU_POOL_EXTENTS) {
		return ~0ull;
	}
	uint64_t off = gpu_ext_off[best], end = off + gpu_ext_len[best];
	bool front = best_at > off, back = best_at + bytes < end;
	if (front && back && gpu_next == GPU_POOL_EXTENTS) {
		return ~0ull;
	}
	if (front) {
		gpu_ext_len[best] = best_at - off;
	}
	if (back) {
		unsigned at = front ? best + 1 : best;
		if (front) {
			memmove(&gpu_ext_off[at + 1], &gpu_ext_off[at], (gpu_next - at) * sizeof(uint64_t));
			memmove(&gpu_ext_len[at + 1], &gpu_ext_len[at], (gpu_next - at) * sizeof(uint64_t));
			gpu_next++;
		}
		gpu_ext_off[at] = best_at + bytes;
		gpu_ext_len[at] = end - (best_at + bytes);
	}
	if (!front && !back) {
		memmove(&gpu_ext_off[best], &gpu_ext_off[best + 1], (gpu_next - best - 1) * sizeof(uint64_t));
		memmove(&gpu_ext_len[best], &gpu_ext_len[best + 1], (gpu_next - best - 1) * sizeof(uint64_t));
		gpu_next--;
	}
	return best_at;
}

static void
gpu_pool_free(uint64_t off, uint64_t bytes)
{
	unsigned i = 0;
	while (i < gpu_next && gpu_ext_off[i] < off) {
		i++;
	}
	bool prev = i > 0 && gpu_ext_off[i - 1] + gpu_ext_len[i - 1] == off;
	bool next = i < gpu_next && off + bytes == gpu_ext_off[i];
	if (prev && next) {
		gpu_ext_len[i - 1] += bytes + gpu_ext_len[i];
		memmove(&gpu_ext_off[i], &gpu_ext_off[i + 1], (gpu_next - i - 1) * sizeof(uint64_t));
		memmove(&gpu_ext_len[i], &gpu_ext_len[i + 1], (gpu_next - i - 1) * sizeof(uint64_t));
		gpu_next--;
	} else if (prev) {
		gpu_ext_len[i - 1] += bytes;
	} else if (next) {
		gpu_ext_off[i] = off;
		gpu_ext_len[i] += bytes;
	} else if (gpu_next < GPU_POOL_EXTENTS) {
		memmove(&gpu_ext_off[i + 1], &gpu_ext_off[i], (gpu_next - i) * sizeof(uint64_t));
		memmove(&gpu_ext_len[i + 1], &gpu_ext_len[i], (gpu_next - i) * sizeof(uint64_t));
		gpu_ext_off[i] = off;
		gpu_ext_len[i] = bytes;
		gpu_next++;
	} else {
		printf("[PUGPU]: pool extent list full: %#llx bytes at %#llx lost\n", bytes, off);
	}
}

/* For level 13: a buffer from the pool, with its physical address. */
static vm_offset_t
gpu_pool_take(uint64_t bytes, uint64_t *pa)
{
	uint64_t off = gpu_pool_alloc(bytes, 0x1000);
	if (off == ~0ull) {
		return 0;
	}
	*pa = gpu_pool_pa + off;
	return gpu_pool_map(off, bytes);        /* kept for the rest of the boot */
}

static uint32_t
pkt4(uint32_t reg, uint32_t cnt)
{
	return 0x40000000u | cnt | (pm4_parity(cnt) << 7) | ((reg & 0x3ffffu) << 8) | (pm4_parity(reg) << 27);
}

/* A8XX registers for the submission frame (gen8_reg.h; a6xx.xml CP_SCRATCH_GLOBAL at 0x82a). */
#define RBBM_PERFCTR_SRAM_INIT_CMD        0x449u
#define RBBM_SLICE_PERFCTR_SRAM_INIT_CMD  0x5e8u
#define RBBM_PERFCTR_SRAM_INIT_STATUS     0x19fu
#define CP_SCRATCH_GLOBAL2                0x82cu
/* msm_rbmemptrs in the scratch page: rptr +0, fence +4, bv_rptr +8, bv_fence +12; the CP's
 * read-pointer copies already sit at scratch + 0x100 and + 0x108 (level 10). */
#define MEMPTRS_OFF       0x100u

static uint32_t gpu_seqno;

/* The last submissions, by fence (0193, gpu_hang_dump). */
#define GPU_HIST 16u
#define GPU_HIST_IBS 64u        /* 0326: the IBs of a submission kept, the first this many */
struct gpu_hist {
	uint32_t seq, thread, n, first, dw0, dwn;
	int client;
	uint64_t ib0, ibn;
	uint32_t nibs;
	uint64_t ibs[GPU_HIST_IBS];
	uint32_t dws[GPU_HIST_IBS];
};
static struct gpu_hist *gpu_hist;   /* wuji: allocated by pandora_gpu_init */

/*
 * gpu-hyper: the frame-time rule of the governor (ios-hyper gov_thread's "longest submission", APSL-2.0) without CP timestamps:
 * pandora_gpu_submit notes each fence's submit time; the fence interrupt takes the retired fence's time on the GPU as the
 * stretch from the later of its submission and the previous retirement to now, and keeps the longest one until the governor's
 * next look. Interrupts that retire several fences give the whole stretch to the last one (an over-estimate: the GPU speeds
 * up a little more). Only while gpu_gov_frames is set; without the interrupt the rule has no data and load alone decides.
 */
static uint64_t gpu_sub_abs[GPU_HIST];
static uint32_t gpu_sub_seq[GPU_HIST];
static uint64_t gpu_frame_retire_abs, gpu_frame_longest_abs;
static uint32_t gpu_frame_retire_seq;
static bool gpu_gov_frames;

static void
ring_put_n(uint32_t op, const uint32_t *p, uint32_t n)
{
	ring_put(pkt7(op, n));
	for (uint32_t i = 0; i < n; i++) {
		ring_put(p[i]);
	}
}

/* Where each submission ends in the ring: with IFPC the room is counted from the last retired one, not from CP_RB_RPTR. */
#define GPU_RING_ENDS 64u
static uint32_t gpu_ring_end[GPU_RING_ENDS];

/* One submission as a7xx_submit (Linux) and NativeAdrenoRing frame it: BR, the context entry of
 * a6xx_set_pagetable on the first one, cache flush and invalidate, THREAD (BR 1 or BOTH 3) and
 * IFPC off, the IB, then the fence: scratch, CCU invalidates, BV timestamp, BR waits for it,
 * ring timestamp, BOTH, IFPC on. Returns the sequence number. */
static uint32_t
gpu_submit(const uint64_t *ib, const uint32_t *dwords, unsigned n, uint32_t thread, bool reset)
{
	const uint64_t mem = gpu_bufs[2].iova + MEMPTRS_OFF, fence = mem + 4, bv = mem + 12;
	const uint32_t seq = ++gpu_seqno;
	uint32_t v;
	v = 0x80000001u; ring_put_n(0x17, &v, 1);               /* CP_THREAD_CONTROL SYNC|BR */
	if (reset) {
		const uint32_t wait[4] = { 0, (uint32_t)fence, (uint32_t)(fence >> 32), seq - 1 };
		ring_put_n(0x14, wait, 4);                       /* CP_WAIT_TIMESTAMP */
		v = 0x80000003u; ring_put_n(0x17, &v, 1);
		v = 0xf; ring_put_n(0x1f, &v, 1);                /* CP_RESET_CONTEXT_STATE */
		v = 0x80000003u; ring_put_n(0x17, &v, 1);
		v = 0x26; ring_put_n(0x46, &v, 1);               /* LRZ_FLUSH_INVALIDATE */
		v = 0x80000001u; ring_put_n(0x17, &v, 1);
		ring_put(pkt4(RBBM_PERFCTR_SRAM_INIT_CMD, 1));
		ring_put(1);
		ring_put(pkt4(RBBM_SLICE_PERFCTR_SRAM_INIT_CMD, 1));
		ring_put(1);
		v = 0x31; ring_put_n(0x46, &v, 1);               /* CACHE_INVALIDATE */
		const uint32_t sram[6] = { 3, RBBM_PERFCTR_SRAM_INIT_STATUS, 0, 1, 1, 0 };
		ring_put_n(0x3c, sram, 6);                       /* CP_WAIT_REG_MEM, WRITE_EQ */
	}
	v = 0x32; ring_put_n(0x46, &v, 1);                       /* CACHE_FLUSH7 */
	v = 0x33; ring_put_n(0x46, &v, 1);                       /* CACHE_INVALIDATE7 */
	ring_put_n(0x26, NULL, 0);                               /* CP_WAIT_FOR_IDLE */
	ring_put_n(0x17, &thread, 1);
	v = 0x101; ring_put_n(0x65, &v, 1);                      /* CP_SET_MARKER: IFPC off */
	for (unsigned i = 0; i < n; i++) {
		const uint32_t ibp[3] = { (uint32_t)ib[i], (uint32_t)(ib[i] >> 32), dwords[i] };
		ring_put_n(0x3f, ibp, 3);                        /* CP_INDIRECT_BUFFER */
	}
	ring_put(pkt4(CP_SCRATCH_GLOBAL2, 1));
	ring_put(seq);
	v = 1; ring_put_n(0x17, &v, 1);
	v = 0x18; ring_put_n(0x46, &v, 1);                       /* CCU_INVALIDATE_DEPTH */
	v = 0x19; ring_put_n(0x46, &v, 1);                       /* CCU_INVALIDATE_COLOR */
	v = 2; ring_put_n(0x17, &v, 1);
	const uint32_t bvw[4] = { 0x31u | (1u << 27), (uint32_t)bv, (uint32_t)(bv >> 32), seq };
	ring_put_n(0x46, bvw, 4);                                /* BV timestamp */
	v = 1; ring_put_n(0x17, &v, 1);
	const uint32_t bvwait[4] = { 0, (uint32_t)bv, (uint32_t)(bv >> 32), seq };
	ring_put_n(0x14, bvwait, 4);
	const uint32_t fw[4] = { 0x31u | (1u << 27) | (1u << 31), (uint32_t)fence, (uint32_t)(fence >> 32), seq };
	ring_put_n(0x46, fw, 4);                                 /* ring timestamp, IRQ */
	v = 3; ring_put_n(0x17, &v, 1);
	v = 0x100; ring_put_n(0x65, &v, 1);                      /* IFPC on */
	gpu_ring_end[seq % GPU_RING_ENDS] = ring_wptr;
	ring_kick();
	return seq;
}

/* Until the ring timestamp reaches seq, at most ms; logs both timestamps and CP_SCRATCH_GLOBAL(2). */
static bool
gpu_wait_fence(uint32_t seq, unsigned ms)
{
	const volatile uint32_t *mem = (const volatile uint32_t *)(gpu_bufs[2].va + MEMPTRS_OFF);
	uint32_t f = 0;
	for (unsigned t = 0; t < ms * 10; t++) {
		flush_dcache64((addr64_t)gpu_bufs[2].pa + MEMPTRS_OFF, 16, TRUE);
		f = mem[1];
		if ((int32_t)(f - seq) >= 0) {
			break;
		}
		delay(100);
	}
	bool ok = (int32_t)(f - seq) >= 0;
	printf("[PUGPU]: fence %u %s: ring timestamp %u, bv timestamp %u, scratch_global2 %u\n", seq,
	    ok ? "reached" : "NOT reached", f, mem[3], gr(CP_SCRATCH_GLOBAL2));
	(void)ring_idle(10);
	return ok;
}

#define GPU_TEST_IOVA     0x1f000000ull     /* below the user windows of level 14 */

static bool
gpu_level13(void)
{
	bool ok;
	if (!gpu_pool_bytes) {
		printf("[PUGPU]: no buffer pool\n");
		return false;
	}
	/* A 64 KiB buffer: the IB at +0, its target at +0x8000, mapped at the first user address. */
	uint64_t bo_pa;
	vm_offset_t bo = gpu_pool_take(0x10000, &bo_pa);
	gpu_step("SMMU: map a pool buffer at 0x20000000");
	if (!bo || !smmu_map(&gpu_smmu, GPU_TEST_IOVA, bo_pa, 0x10000, ArmSmmu4KRead | ArmSmmu4KWrite)) {
		printf("[PUGPU]: test buffer not mapped\n");
		return false;
	}
	printf("[PUGPU]: test buffer pa %#llx at iova %#llx; table pages used %u of %u\n", bo_pa,
	    GPU_TEST_IOVA, gpu_smmu.tnext, gpu_smmu.tpages);

	ok = gpu_oob_up();
	if (!ok) {
		printf("[PUGPU]: OOB GPU_SET NOT ACKED\n");
		return false;
	}
	/* Two submissions: the first with the context entry and the IB on BR, the second with the
	 * IB on BOTH as a7xx_submit runs user IBs. Each IB writes its own word. */
	static const uint32_t threads[2] = { 1, 3 };
	bool all = true;
	for (unsigned k = 0; k < 2 && all; k++) {
		uint32_t *ib = (uint32_t *)(bo + 0x100 * k);
		const uint64_t target = GPU_TEST_IOVA + 0x8000 + 4 * k;
		ib[0] = pkt7(0x3d, 3);          /* CP_MEM_WRITE */
		ib[1] = (uint32_t)target;
		ib[2] = (uint32_t)(target >> 32);
		ib[3] = 0x13130000u + k;
		gpu_pool_sync(bo_pa - gpu_pool_pa + 0x100 * k, 16, false);
		char what[64];
		snprintf(what, sizeof(what), "CP: framed submission %u (IB on %s)", k + 1, k ? "BOTH" : "BR");
		gpu_step(what);
		const uint64_t ibva = GPU_TEST_IOVA + 0x100 * k;
		const uint32_t ibdw = 4;
		uint32_t seq = gpu_submit(&ibva, &ibdw, 1, threads[k], k == 0);
		bool f = gpu_wait_fence(seq, 1000);
		gpu_pool_sync(bo_pa - gpu_pool_pa + 0x8000, 64, true);
		uint32_t w = ((const volatile uint32_t *)(bo + 0x8000))[k];
		printf("[PUGPU]: submission %u: buffer word %u = %08x (want %08x)\n", seq, k, w, 0x13130000u + k);
		all = f && w == 0x13130000u + k;
	}
	gpu_oob_down();
	return all;
}

/* ---- level 14: buffer objects and submissions for the user client ------------------------------ */

/*
 * What iokit/Kernel/arm/PandoraAdrenoGpu.cpp (NativeAdreno's user ABI) stands on: buffers from the
 * pool with handles, GPU mappings at addresses the client picks inside its window, CPU views
 * by token, framed submissions and fence waits. One lock for everything, as NativeAdreno's
 * global lock; OOB GPU_SET is held from level 14 on, so the GPU never powers down under us.
 * Windows as NativeAdrenoPublish lays them out: 1 GiB at 0x20000000, then three of 0xaaa9000.
 */
LCK_GRP_DECLARE(gpu_lck_grp, "pandora_gpu");
LCK_MTX_DECLARE(gpu_lock, &gpu_lck_grp);

#define GPU_MAX_BOS       4096u
#define GPU_MAX_CLIENTS   15u       /* 0332: the 4 GiB windows at 4..64 GiB of the 36-bit space (4 with the 32-bit layout) */
#define GPU_MAX_IBS       128u      /* NativeAdrenoAbiMaxBuffers (tools/turnip/abi_128.py, 0194) */
struct gpu_bo {
	bool used;
	int client;
	uint32_t gen, perm, leases;
	uint64_t off, bytes, iova;      /* iova 0 = not mapped */
	uint64_t *pages;                /* an imported buffer's 4K pages (BoImport, patch 0187), else NULL */
	void *ref;                      /* its pinning descriptor, given back by pandora_gpu_release_ref */
	bool readonly;                  /* imported pages the caller may only read: the GPU maps them read-only */
	uint32_t meta_len;
	char meta[64];
	uint32_t map_seq;               /* 0327: the last fence issued when it was mapped */
};
/* wuji: allocated by pandora_gpu_init (576 KiB): as a static array it outgrew the kernel's __DATA slot in the 24A446 fileset layout. */
static struct gpu_bo *gpu_bos;

/* iokit/Kernel/arm/PandoraAdrenoGpu.cpp: unpin an imported buffer's pages. */
extern void pandora_gpu_release_ref(void *ref);

/* Under the lock: take a buffer's GPU mapping away; false when the TLB invalidate did not finish. */
static bool
gpu_bo_unmap(struct gpu_bo *b)
{
	bool ok = true;
	if (b->iova) {
		ok = smmu_unmap(&gpu_smmu, b->iova, b->bytes);
		b->iova = 0;
	}
	return ok;
}

/* Under the lock: free the slot; GIVE_BACK returns its memory (the pool range, the import's pinned pages). wuji: without
 * it the memory stays taken for good, since the GPU may still reach it. */
static void
gpu_bo_drop(struct gpu_bo *b, bool give_back)
{
	if (b->pages) {
		kfree_data(b->pages, (vm_size_t)(b->bytes >> 12) * sizeof(uint64_t));
		if (give_back) {
			pandora_gpu_release_ref(b->ref);
		}
	} else if (give_back) {
		gpu_pool_free(b->off, b->bytes);
	}
	b->pages = NULL;
	b->ref = NULL;
	b->used = false;
}

/* Under the lock: unmap and give back a buffer, from the pool or imported. */
static void
gpu_bo_release(struct gpu_bo *b)
{
	gpu_bo_drop(b, gpu_bo_unmap(b));
}

/*
 * wuji: buffers of a closed client whose work had not retired (pandora_gpu_close): unmapped, so the GPU faults rather than
 * reach memory given to someone else, but kept (client -1, the fence to wait for in map_seq) until that fence retires.
 * Under the lock.
 */
#define GPU_BO_ZOMBIE   (-1)
#define GPU_BO_PENDING  (-2)    /* being zeroed by pandora_gpu_bo_alloc outside the lock */
static uint32_t gpu_zombies;
static bool gpu_fence_done(uint32_t seq);

static void
gpu_bo_reap(void)
{
	for (unsigned i = 0; gpu_zombies && i < GPU_MAX_BOS; i++) {
		struct gpu_bo *b = &gpu_bos[i];
		if (b->used && b->client == GPU_BO_ZOMBIE && gpu_fence_done(b->map_seq)) {
			gpu_bo_drop(b, true);
			gpu_zombies--;
		}
	}
}
static struct {
	bool used, reset;
	uint64_t va_start, va_size;
	int pid;                        /* the opening process: its connections share one window */
	unsigned window;                /* gpu_window_of index */
	char name[24];                  /* the opening process (patch 0189: the watch log) */
	uint32_t allocs, imports, maps, submits, frees, fence;
} gpu_clients[GPU_MAX_CLIENTS];
/*
 * 0219: client windows. With the GPU context's input at 36 bits (GPU_INPUT_BITS) each client gets 4 GiB from
 * 4 GiB * (client + 1), as msm gives each process a private 4 GiB at 0x1_0000_0000
 * (adreno_private_address_space_size); one shared table here, so the windows sit side by side. r2g: in the 32-bit
 * layout below backboardd had a 178 MiB window (vktest had opened first and taken the 1 GiB one) and ran out of it:
 * CoreAnimation's frame buffers were refused (OutOfMemory) and those frames went to the screen undrawn. The 32-bit
 * layout (NativeAdrenoPublish's) stays for an SMMU that cannot take 36 bits.
 */
static const uint64_t gpu_window32[GPU_MAX_CLIENTS][2] = {
	{ 0x20000000ull, 0x40000000ull }, { 0x60000000ull, 0xaaa9000ull },
	{ 0x6aaa9000ull, 0xaaa9000ull }, { 0x75552000ull, 0xaaa9000ull },
};

static void
gpu_window_of(unsigned client, uint64_t *start, uint64_t *size)
{
	if (gpu_smmu.tcfg.input_bits >= 36) {
		*start = (uint64_t)(client + 1) << 32;
		*size = 1ull << 32;
	} else {
		*start = gpu_window32[client][0];
		*size = gpu_window32[client][1];
	}
}
/* gpu_ready declared earlier so HFI/WPTR logging can rate-limit cleanly after bring-up. */
static uint32_t gpu_bo_gen;
static uint32_t gpu_chip_id = 0x44050a01u;

uint32_t pandora_gpu_chip_id(void);
uint32_t
pandora_gpu_chip_id(void)
{
	return gpu_chip_id;
}

/* Clear the leaves of [iova, iova + bytes), then invalidate them in the TLB (0224: smmu_tlb_inv);
 * table pages stay. wuji: false when the invalidate did not finish (the GPU may still reach the old pages). */
static bool
smmu_unmap(struct smmu_ctx *c, uint64_t iova, uint64_t bytes)
{
	uint64_t pool = c->tables.root_physical;
	unsigned in = c->tcfg.input_bits, start = c->tables.start_level;
	uint64_t *t = NULL, block = UINT64_MAX;  /* the leaf table of the 2 MiB block (NULL: none) */
	uint64_t run = 0, run_end = 0;          /* leaves cleared, not yet cleaned (physical) */
	for (uint64_t off = 0; off < bytes; off += 0x1000) {
		uint64_t va = iova + off;
		if ((va >> 21) != block) {
			t = (uint64_t *)c->tva;
			for (unsigned level = start; level < 3 && t; level++) {
				unsigned shift = 39 - 9 * level, width = level == start ? in - shift : 9;
				uint64_t e = t[(va >> shift) & ((1u << width) - 1)];
				t = e ? (uint64_t *)(c->tva + ((e & 0xfffffffff000ull) - pool)) : NULL;
			}
			block = va >> 21;
		}
		if (t) {
			uint64_t *leaf = &t[(va >> 12) & 511];
			*leaf = 0;
			const uint64_t lpa = pool + ((vm_offset_t)leaf - c->tva);
			if (lpa != run_end || (lpa & 0xfff) == 0) {
				smmu_clean_run(run, run_end);
				run = lpa;
			}
			run_end = lpa + 8;
		}
	}
	smmu_clean_run(run, run_end);
	__asm__ volatile ("dsb sy" ::: "memory");
	return smmu_tlb_inv(c, iova, bytes);
}

/* wuji: whether mapped buffer B holds [va, va + len), without a sum that can wrap. */
static bool
gpu_bo_holds(const struct gpu_bo *b, uint64_t va, uint64_t len)
{
	return va >= b->iova && va - b->iova <= b->bytes && len <= b->bytes - (va - b->iova);
}

static struct gpu_bo *
gpu_bo_get(int client, uint64_t handle)
{
	uint32_t idx = (uint32_t)handle - 1, gen = (uint32_t)(handle >> 32);
	if (idx >= GPU_MAX_BOS || !gpu_bos[idx].used || gpu_bos[idx].client != client || gpu_bos[idx].gen != gen) {
		return NULL;
	}
	return &gpu_bos[idx];
}

static bool
gpu_fence_done(uint32_t seq)
{
	const volatile uint32_t *mem = (const volatile uint32_t *)(gpu_bufs[2].va + MEMPTRS_OFF);
	flush_dcache64((addr64_t)gpu_bufs[2].pa + MEMPTRS_OFF, 16, TRUE);
	return (int32_t)(mem[1] - seq) >= 0;
}

static uint32_t gpu_submitted_seqno;

/* The last fence issued to the hardware ring, 0 while the GPU is not up (0192: display sync before DPU flip). */
uint32_t pandora_gpu_issued(void);
uint32_t
pandora_gpu_issued(void)
{
	return gpu_ready ? __atomic_load_n(&gpu_submitted_seqno, __ATOMIC_ACQUIRE) : 0u;
}

/*
 * Patch 0216: the GPU's interrupt. Every submission ends with a ring timestamp event that has its IRQ bit
 * set (gpu_submit), and hw_init leaves CP_CACHE_FLUSH_TS in RBBM_INT_0_MASK (A8XX_INT_MASK), so the GPU
 * raises its line (DT kgsl_3d0_irq, SPI 300 = INTID 332, level) when a fence lands, as Linux a8xx and KGSL
 * expect. iokit/Kernel/arm/PandoraAdrenoGpu.cpp takes the line from /arm-io/gpu through the GIC controller
 * (SweetGIC.cpp) with a filter that calls pandora_gpu_irq: read RBBM_INT_0_STATUS, write it to
 * RBBM_INT_CLEAR_CMD (Linux a8xx_irq), wake the fence waiters. Waiters sleep on gpu_fence_chan instead of
 * polling every 100 us; they also wake every 2 ms and look again, and a fence found done then without its
 * interrupt is counted ("missed"). The line is enabled once the GPU is up (level 14) and the controller has
 * registered it; boot-arg pandora_gpu_irq=0 keeps the polling. 64 interrupts in a row with nothing in the
 * status turn it off again (the line would otherwise fire forever) and the waiters poll.
 */
static int gpu_fence_chan;
static bool gpu_irq_on;                          /* waiters sleep on gpu_fence_chan */
static int gpu_irq_state;                        /* 0 none, 1 starting, 2 on, 3 off (refused or given up) */
static void (*gpu_irq_enable)(void);             /* PandoraAdrenoGpu.cpp: enable the event source */
static uint64_t gpu_irq_count, gpu_irq_fences, gpu_irq_empty, gpu_wait_sleeps, gpu_wait_missed;
static uint32_t gpu_irq_other, gpu_irq_empty_run, gpu_irq_fenced;
static uint32_t gpu_irq_fenced_run;
#define GMU_PWR_COL_KEEPALIVE     0x1f7e4u
#define GMU_AO_AHB_FENCE_CTRL     0x23b10u
#define GMU_AO_COUNTER_L          0x1f840u
#define GMU_AO_COUNTER_H          0x1f841u

/* gpu-hyper: in the fence interrupt, the time on the GPU of the fence that just retired (see gpu_sub_abs). */
static void
gpu_frame_note(void)
{
	const volatile uint32_t *mem = (const volatile uint32_t *)(gpu_bufs[2].va + MEMPTRS_OFF);
	flush_dcache64((addr64_t)gpu_bufs[2].pa + MEMPTRS_OFF, 16, TRUE);
	const uint32_t r = mem[1];
	if (r == gpu_frame_retire_seq) {
		return;
	}
	const uint64_t now = mach_absolute_time();
	const uint32_t k = r % GPU_HIST;
	if (__atomic_load_n(&gpu_sub_seq[k], __ATOMIC_ACQUIRE) == r) {
		const uint64_t start = MAX(gpu_sub_abs[k], gpu_frame_retire_abs);
		if (now > start && now - start > __atomic_load_n(&gpu_frame_longest_abs, __ATOMIC_RELAXED)) {
			__atomic_store_n(&gpu_frame_longest_abs, now - start, __ATOMIC_RELAXED);
		}
	}
	gpu_frame_retire_seq = r;
	gpu_frame_retire_abs = now;
}

/* In the GPU's interrupt filter (primary interrupt context): 0, or 1 to turn the line off. */
int pandora_gpu_irq(void);
int
pandora_gpu_irq(void)
{
	/* gen8_irq_handler: GX may go off once the status is read, so KEEPALIVE first, then wait for the AHB fence to open. */
	const bool ifpc = gpu_ifpc_live;
	if (ifpc) {
		gmu_wr(GMU_PWR_COL_KEEPALIVE, 1);
		unsigned us = 0;
		while (gmu_rd(GMU_AO_AHB_FENCE_CTRL) != 0 && us < 100) {
			delay(1);
			us++;
		}
		if (us == 100 && gmu_rd(GMU_AO_AHB_FENCE_CTRL) != 0) {
			gpu_irq_fenced++;
			gmu_wr(GMU_PWR_COL_KEEPALIVE, 0);
			/* The line is level-triggered and cannot be cleared behind the fence: 100 us per entry never reaches the storm guard's
			 * rate, so count here and go back to polling instead of holding the boot CPU (and UFS's interrupt) for good. */
			if (++gpu_irq_fenced_run >= 16) {
				__atomic_store_n(&gpu_irq_on, false, __ATOMIC_RELEASE);
				gpu_irq_state = 3;
				thread_wakeup((event_t)&gpu_fence_chan);
				return 1;
			}
			thread_wakeup((event_t)&gpu_fence_chan);
			return 0;
		}
	}
	gpu_irq_fenced_run = 0;
	const uint32_t st = gr(RBBM_INT_0_STATUS);
	gpu_irq_count++;
	if (st == 0) {
		if (ifpc) gmu_wr(GMU_PWR_COL_KEEPALIVE, 0);
		gpu_irq_empty++;
		if (++gpu_irq_empty_run >= 64) {
			__atomic_store_n(&gpu_irq_on, false, __ATOMIC_RELEASE);
			gpu_irq_state = 3;
			thread_wakeup((event_t)&gpu_fence_chan);
			return 1;
		}
		return 0;
	}
	gpu_irq_empty_run = 0;
	gw(RBBM_INT_CLEAR_CMD, st);
	if (ifpc) {
		(void)gr(RBBM_INT_0_STATUS);     /* the clear is posted before GX may go off */
		gmu_wr(GMU_PWR_COL_KEEPALIVE, 0);
	}
	if (st & RBBM_INT_CP_CACHE_FLUSH_TS) {
		gpu_irq_fences++;
		if (__atomic_load_n(&gpu_gov_frames, __ATOMIC_RELAXED)) {
			gpu_frame_note();       /* gpu-hyper */
		}
		thread_wakeup((event_t)&gpu_fence_chan);
	}
	gpu_irq_other |= st & ~RBBM_INT_CP_CACHE_FLUSH_TS;
	return 0;
}

/* Once both the GPU (level 14) and the event source (PandoraAdrenoGpu::start) are there. */
static void
gpu_irq_start(void)
{
	int on = 1;
	(void)PE_parse_boot_argn("pandora_gpu_irq", &on, sizeof(on));
	if (!gpu_ready || !gpu_irq_enable || !on) {
		return;
	}
	int expect = 0;
	if (!__atomic_compare_exchange_n(&gpu_irq_state, &expect, 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
		return;
	}
	const bool gx = gpu_gx_get();
	const uint32_t stale = gx ? gr(RBBM_INT_0_STATUS) : 0;
	if (gx) {
		gw(RBBM_INT_CLEAR_CMD, stale);
		gpu_gx_put();
	}
	gpu_irq_enable();
	/* wuji: the enable may have refused (attach failed), and once attached the handler may turn the line off (storm, 64 empty)
	 * at any moment (pandora_gpu_irq_refuse: state 3, then gpu_irq_on cleared). Here on first, then 1 -> 2 only if nobody
	 * refused meanwhile, so a refusal is never overwritten by "on" (which would leave the waiters sleeping on a masked line). */
	__atomic_store_n(&gpu_irq_on, true, __ATOMIC_SEQ_CST);
	expect = 1;
	if (!__atomic_compare_exchange_n(&gpu_irq_state, &expect, 2, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
		__atomic_store_n(&gpu_irq_on, false, __ATOMIC_RELEASE);
		return;
	}
	printf("[PUGPU]: interrupt on (stale status %08x cleared): fence waits sleep until the GPU's interrupt\n", stale);
}

/* wuji (WujiGpuPerf.c): the line could not be attached, stormed or stayed silent; the waiters go back to polling. Any context. */
void pandora_gpu_irq_refuse(void);
void
pandora_gpu_irq_refuse(void)
{
	/* State first, then off: against gpu_irq_start's "on, then 1 -> 2", one of the two always ends with the line off. */
	__atomic_store_n(&gpu_irq_state, 3, __ATOMIC_SEQ_CST);
	__atomic_store_n(&gpu_irq_on, false, __ATOMIC_SEQ_CST);
	thread_wakeup((event_t)&gpu_fence_chan);
}

/* wuji (WujiGpuPerf.c): interrupts, fence interrupts, empty ones, waiter sleeps, fences found done after a timed-out sleep, state. */
void pandora_gpu_irq_stats(uint64_t out[6]);
void
pandora_gpu_irq_stats(uint64_t out[6])
{
	out[0] = gpu_irq_count;
	out[1] = gpu_irq_fences;
	out[2] = gpu_irq_empty;
	out[3] = gpu_wait_sleeps;
	out[4] = gpu_wait_missed;
	out[5] = (uint64_t)__atomic_load_n(&gpu_irq_state, __ATOMIC_ACQUIRE) | ((uint64_t)gpu_irq_other << 32);
}

/* PandoraAdrenoGpu.cpp: its event source exists (still disabled); ENABLE turns the line on. */
void pandora_gpu_irq_attach(void (*enable)(void));
void
pandora_gpu_irq_attach(void (*enable)(void))
{
	gpu_irq_enable = enable;
	gpu_irq_start();
}

/* Without the lock: until fence seq or the timeout (0 = look once). 0, ETIMEDOUT, EINVAL. */
int pandora_gpu_wait(uint64_t fence, uint64_t timeout_ns);
int
pandora_gpu_wait(uint64_t fence, uint64_t timeout_ns)
{
	uint32_t seq = (uint32_t)fence;
	if (fence >> 32 || (int32_t)(seq - gpu_seqno) > 0) {
		return EINVAL;
	}
	if (!__atomic_load_n(&gpu_irq_on, __ATOMIC_ACQUIRE)) {
		/* wuji: polls 64, 128, then every 256 us (was every 100 us: about 10,000 timer wakeups a second for each
		 * waiter), never past the timeout. */
		uint64_t t0 = mach_absolute_time(), ns = 0, step = 64;
		while (!gpu_fence_done(seq)) {
			absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
			if (ns >= timeout_ns) {
				return ETIMEDOUT;
			}
			delay((int)MIN(step, (timeout_ns - ns) / 1000 + 1));   /* (no + 999: a UINT64_MAX timeout wrapped to 0) */
			step = MIN(step * 2, 256ull);
		}
		return 0;
	}
	uint64_t now = mach_absolute_time(), span, slice;
	nanoseconds_to_absolutetime(MIN(timeout_ns, 60ull * NSEC_PER_SEC), &span);
	nanoseconds_to_absolutetime(2 * NSEC_PER_MSEC, &slice);
	const uint64_t end = now + span;
	while (!gpu_fence_done(seq)) {
		now = mach_absolute_time();
		if (now >= end) {
			return ETIMEDOUT;
		}
		(void)assert_wait_deadline((event_t)&gpu_fence_chan, THREAD_UNINT, MIN(end, now + slice));
		if (gpu_fence_done(seq)) {
			(void)clear_wait(current_thread(), THREAD_AWAKENED);
			break;
		}
		gpu_wait_sleeps++;
		if (thread_block(THREAD_CONTINUE_NULL) == THREAD_TIMED_OUT && gpu_fence_done(seq)) {
			gpu_wait_missed++;
		}
		if (!__atomic_load_n(&gpu_irq_on, __ATOMIC_ACQUIRE)) {   /* turned off meanwhile: poll the rest */
			uint64_t left = 0;
			now = mach_absolute_time();
			absolutetime_to_nanoseconds(end > now ? end - now : 0, &left);
			return pandora_gpu_wait(fence, left);
		}
	}
	return 0;
}

/* A client and its window; -1 while the GPU is not up or all windows are taken. */
int pandora_gpu_open(void);
int
pandora_gpu_open(void)
{
	int c = -1;
	lck_mtx_lock(&gpu_lock);
	/* 0332: 15 windows of 4 GiB with a 36-bit GPU context; the 32-bit layout has 4 (gpu_window32). */
	const unsigned clients = gpu_smmu.tcfg.input_bits >= 36 ? GPU_MAX_CLIENTS : 4;
	/* Windows are per process, not per connection: Turnip-darwin keeps one address heap per process for all its devices
	 * (tu_knl_darwin.cc darwin_process_va, seeded from the first device's window), as the official driver gives every
	 * client the same range in its own table. A second connection of the same process (backboardd's swaptest device,
	 * wuji apfs-65) got the next window and every BoMap from the shared heap was refused (EINVAL -> 0xe00002c2). Its
	 * addresses never collide with the first connection's, so the two share the window; another process gets a window
	 * no open connection uses. */
	const int pid = proc_selfpid();
	int window = -1;
	for (unsigned i = 0; i < clients && window < 0; i++) {
		if (gpu_clients[i].used && gpu_clients[i].pid == pid) {
			window = (int)gpu_clients[i].window;
		}
	}
	for (unsigned w = 0; window < 0 && w < clients; w++) {
		bool taken = false;
		for (unsigned i = 0; i < clients; i++) {
			taken |= gpu_clients[i].used && gpu_clients[i].window == w;
		}
		if (!taken) {
			window = (int)w;
		}
	}
	for (unsigned i = 0; gpu_ready && window >= 0 && i < clients && c < 0; i++) {
		if (!gpu_clients[i].used) {
			gpu_clients[i].used = true;
			gpu_clients[i].reset = true;
			gpu_clients[i].pid = pid;
			gpu_clients[i].window = (unsigned)window;
			gpu_window_of((unsigned)window, &gpu_clients[i].va_start, &gpu_clients[i].va_size);
			gpu_clients[i].allocs = gpu_clients[i].imports = gpu_clients[i].maps = 0;
			gpu_clients[i].submits = gpu_clients[i].frees = gpu_clients[i].fence = 0;
			proc_selfname(gpu_clients[i].name, sizeof(gpu_clients[i].name));
			c = (int)i;
		}
	}
	lck_mtx_unlock(&gpu_lock);
	if (c >= 0) {
		printf("[PUGPU]: client %d (%s) window %#llx+%#llx\n", c, gpu_clients[c].name, gpu_clients[c].va_start,
		    gpu_clients[c].va_size);
	} else if (gpu_ready) {
		char name[24];
		proc_selfname(name, sizeof(name));
		printf("[PUGPU]: %s refused, all %u client windows taken\n", name, clients);
	}
	return c;
}

void pandora_gpu_window(int client, uint64_t *start, uint64_t *size);
void
pandora_gpu_window(int client, uint64_t *start, uint64_t *size)
{
	*start = gpu_clients[client].va_start;
	*size = gpu_clients[client].va_size;
}

/* After the client's work (at most 2 s, as NativeAdrenoPublish waits), every buffer it owns goes. */
void pandora_gpu_close(int client);
void
pandora_gpu_close(int client)
{
	const uint32_t before = gpu_seqno;
	(void)pandora_gpu_wait(before, 2000000000ull);
	lck_mtx_lock(&gpu_lock);
	/* wuji: what the wait left running (or the client's own later work) keeps its buffers' memory until it retires
	 * (gpu_bo_reap), unmapped meanwhile. */
	const uint32_t own = gpu_clients[client].fence;
	const uint32_t fence = (int32_t)(own - before) > 0 ? own : before;
	const bool idle = gpu_fence_done(fence);
	gpu_bo_reap();
	unsigned n = 0, kept = 0;
	for (unsigned i = 0; i < GPU_MAX_BOS; i++) {
		struct gpu_bo *b = &gpu_bos[i];
		if (b->used && b->client == client) {
			if (idle) {
				gpu_bo_release(b);
			} else if (!gpu_bo_unmap(b)) {
				gpu_bo_drop(b, false);
			} else {
				b->client = GPU_BO_ZOMBIE;
				b->map_seq = fence;
				gpu_zombies++;
				kept++;
			}
			n++;
		}
	}
	gpu_clients[client].used = false;
	lck_mtx_unlock(&gpu_lock);
	printf("[PUGPU]: client %d closed, %u buffers freed\n", client, n);
	if (kept) {
		GPU_LOG("[PUGPU]: client %d: GPU busy at close, %u buffers kept until fence %u\n", client, kept, fence);
	}
}

/*
 * 0331: buffer slots are handed out next-fit, from just after the last one given, so a slot just freed is not given
 * again at once. Turnip's Darwin backend keeps its tu_bo structs in an array indexed by the slot, and its
 * darwin_bo_finish zeroed a struct only after the BoFree of its slot: an allocation in between got the same slot
 * (the lowest free one), filled the same struct, and had it zeroed under its owner (post23/26/27: addresses of
 * 0 plus an offset). tools/turnip/pandora_bo_finish_order.py fixes the order; this keeps a freed slot out of use
 * for a while as well, as NativeAdreno's handles come from a counter. Under the lock; GPU_MAX_BOS when all are taken.
 */
static unsigned gpu_bo_cursor;

static unsigned
gpu_bo_free_slot(void)
{
	for (unsigned t = 0; t < GPU_MAX_BOS; t++) {
		const unsigned i = (gpu_bo_cursor + t) % GPU_MAX_BOS;
		if (!gpu_bos[i].used) {
			gpu_bo_cursor = (i + 1) % GPU_MAX_BOS;
			return i;
		}
	}
	return GPU_MAX_BOS;
}

int pandora_gpu_bo_alloc(int client, uint64_t bytes, uint32_t align_log2, uint64_t *handle);
int
pandora_gpu_bo_alloc(int client, uint64_t bytes, uint32_t align_log2, uint64_t *handle)
{
	if (!bytes || (bytes & 0xfff) || bytes > (256ull << 20) || align_log2 < 12 || align_log2 > 24) {
		return EINVAL;
	}
	int err = ENOMEM;
	lck_mtx_lock(&gpu_lock);
	gpu_bo_reap();
	const unsigned i = gpu_bo_free_slot();   /* 0331 */
	const uint64_t off = i < GPU_MAX_BOS ? gpu_pool_alloc(bytes, 1ull << align_log2) : ~0ull;
	if (off != ~0ull) {
		struct gpu_bo *b = &gpu_bos[i];
		/* Zeroed, and out of the CPU caches when the kernel's view is cacheable: the
		 * client maps it write-combined and the GPU reads it non-cacheably. wuji: zeroed without the lock (up to
		 * 256 MiB held every submission up), the slot taken but no one's (GPU_BO_PENDING) meanwhile. */
		*b = (struct gpu_bo){ .used = true, .client = GPU_BO_PENDING, .off = off, .bytes = bytes };
		lck_mtx_unlock(&gpu_lock);
		gpu_pool_zero(off, bytes);
		lck_mtx_lock(&gpu_lock);
		if (!gpu_clients[client].used) {     /* closed meanwhile */
			gpu_bo_drop(b, true);
		} else {
			b->client = client;
			b->gen = ++gpu_bo_gen;
			*handle = ((uint64_t)b->gen << 32) | (i + 1);
			err = 0;
			gpu_clients[client].allocs++;
		}
	} else {
		static uint32_t nomem_logs;
		if (nomem_logs < 4u) {
			nomem_logs++;
			uint64_t free_sum = 0, free_max = 0;
			for (unsigned e = 0; e < gpu_next; e++) {
				free_sum += gpu_ext_len[e];
				if (gpu_ext_len[e] > free_max) free_max = gpu_ext_len[e];
			}
			printf("[PUGPU]: bo_alloc ENOMEM c=%d req=%llu align=%u slot=%u/%u ext=%u/%u free=%llu/%llu MiB max=%llu MiB\n",
			    client, (unsigned long long)bytes, align_log2, i, GPU_MAX_BOS, gpu_next, GPU_POOL_EXTENTS,
			    (unsigned long long)(free_sum >> 20), (unsigned long long)(gpu_pool_bytes >> 20),
			    (unsigned long long)(free_max >> 20));
		}
	}
	lck_mtx_unlock(&gpu_lock);
	return err;
}

/* PERM bit 0 read (required), bit 1 write; the address must lie inside the client's window. */
int pandora_gpu_bo_map(int client, uint64_t handle, uint64_t iova, uint32_t perm);

/* Whether a buffer's GPU mapping is IO coherent: own buffers, imports the GPU only reads, and (gpu_import_rw_coherent) writable
 * imports in RAM other than the display's scanout. */
static bool
gpu_map_coherent(const struct gpu_bo *b, uint32_t perm)
{
	if (!gpu_coherent || !gpu_hw_coherent) {
		return false;
	}
	if (b->pages == NULL || !(perm & 2)) {
		return true;
	}
	const uint64_t pa = b->pages[0];
	return gpu_import_rw_coherent && pmap_valid_address(pa) && (pa < gpu_nc_lo || pa >= gpu_nc_hi);
}

int
pandora_gpu_bo_map(int client, uint64_t handle, uint64_t iova, uint32_t perm)
{
	int err = 0;
	lck_mtx_lock(&gpu_lock);
	struct gpu_bo *b = gpu_bo_get(client, handle);
	uint64_t ws = gpu_clients[client].va_start, we = ws + gpu_clients[client].va_size;
	/* wuji: no iova + bytes, which wraps for a large iova and let a mapping outside the window through */
	if (!b || (iova & 0xfff) || !(perm & 1) || (perm & ~3u) || iova < ws || iova >= we || b->bytes > we - iova) {
		err = EINVAL;
	} else if (b->iova) {
		err = EBUSY;
	} else if (!smmu_map_pages(&gpu_smmu, iova, gpu_pool_pa + b->off, b->pages, b->bytes,
	    ArmSmmu4KRead | ((perm & 2) && !b->readonly ? ArmSmmu4KWrite : 0) |
	    /* As the official NativeAdrenoUserClient.cpp:371: own buffers coherent; an import only when the GPU never writes it (the
	     * display's scanout, imported writable, stays non-cacheable: wuji apfs-58 showed every GPU frame missing from it). */
	    (gpu_map_coherent(b, perm) ? GPU_MAP_COHERENT : 0u))) {
		err = EEXIST;
	} else {
		b->iova = iova;
		b->perm = perm;
		b->map_seq = gpu_seqno;
		gpu_clients[client].maps++;
	}
	lck_mtx_unlock(&gpu_lock);
	return err;
}

/* 0327: the last GPU_FREED buffers freed through pandora_gpu_bo_free, for pandora_gpu_check_handles. */
#define GPU_FREED 256u
static struct gpu_freed {
	uint64_t handle, iova, bytes, abs;
	int client;
	uint32_t seq;
} *gpu_freed;   /* wuji: allocated by pandora_gpu_init */
static uint32_t gpu_freed_next;

/* Refused while CPU views remain; waits for the client's own submissions so far, then unmaps and frees.
 * 0318: a buffer is the client's alone, so only its own work can still use it. Before, every client's submissions
 * were waited for: each of backboardd's frees (about 20 a second) waited for the posters' frames too, and Turnip
 * makes the free while holding the lock its next allocation needs (post11). */
int pandora_gpu_bo_free(int client, uint64_t handle);
int
pandora_gpu_bo_free(int client, uint64_t handle)
{
	const uint32_t own = gpu_clients[client].fence;
	if (own != 0 && pandora_gpu_wait(own, 2000000000ull)) {
		return EBUSY;
	}
	int err = 0;
	lck_mtx_lock(&gpu_lock);
	struct gpu_bo *b = gpu_bo_get(client, handle);
	if (!b) {
		err = EINVAL;
	} else if (b->leases) {
		err = EBUSY;
	} else {
		gpu_freed[gpu_freed_next++ % GPU_FREED] = (struct gpu_freed){ .handle = handle, .iova = b->iova,
			                                                     .bytes = b->bytes, .client = client,
			                                                     .seq = gpu_seqno, .abs = mach_absolute_time() };
		gpu_bo_release(b);
		gpu_clients[client].frees++;
	}
	lck_mtx_unlock(&gpu_lock);
	return err;
}

/* CPU views: DELTA +1 takes a lease and returns the token (entry + 1), -1 gives one back; the
 * token's physical range for clientMemoryForType. */
int pandora_gpu_bo_lease(int client, uint64_t handle, int delta, uint32_t *token, uint64_t *bytes,
    uint32_t *leases);
int
pandora_gpu_bo_lease(int client, uint64_t handle, int delta, uint32_t *token, uint64_t *bytes,
    uint32_t *leases)
{
	int err = 0;
	lck_mtx_lock(&gpu_lock);
	struct gpu_bo *b = gpu_bo_get(client, handle);
	if (!b || b->pages || (delta < 0 && !b->leases)) {     /* an imported buffer has no CPU view token */
		err = EINVAL;
	} else {
		b->leases += delta;
		*token = (uint32_t)(b - gpu_bos) + 1;
		*bytes = b->bytes;
		*leases = b->leases;
	}
	lck_mtx_unlock(&gpu_lock);
	return err;
}

/*
 * BoImport: a buffer over the caller's own pinned pages (an IOSurface's), PAGES[N] physical, REF
 * the descriptor that pins them. It keeps the caller's CPU mapping and cache mode; the GPU maps
 * it non-cacheable, and every submission of the client cleans and invalidates those pages first.
 * READONLY: the caller's mapping is read-only (bb9: a surface backboardd only reads); the GPU
 * mapping then has no write permission whatever BoMap asks.
 */
int pandora_gpu_bo_import(int client, const uint64_t *pages, uint32_t n, void *ref, bool readonly,
    uint64_t *handle);
int
pandora_gpu_bo_import(int client, const uint64_t *pages, uint32_t n, void *ref, bool readonly,
    uint64_t *handle)
{
	if (!n || n > (256u << 20) >> 12) {
		return EINVAL;
	}
	uint64_t *copy = kalloc_data(n * sizeof(uint64_t), Z_WAITOK);
	if (!copy) {
		return ENOMEM;
	}
	memcpy(copy, pages, n * sizeof(uint64_t));
	int err = ENOMEM;
	lck_mtx_lock(&gpu_lock);
	gpu_bo_reap();
	const unsigned i = gpu_bo_free_slot();   /* 0331 */
	if (i < GPU_MAX_BOS) {
		struct gpu_bo *b = &gpu_bos[i];
		*b = (struct gpu_bo){ .used = true, .client = client, .gen = ++gpu_bo_gen,
			              .bytes = (uint64_t)n << 12, .pages = copy, .ref = ref,
			              .readonly = readonly };
		*handle = ((uint64_t)b->gen << 32) | (i + 1);
		err = 0;
		gpu_clients[client].imports++;
	}
	lck_mtx_unlock(&gpu_lock);
	if (err) {
		kfree_data(copy, n * sizeof(uint64_t));
	}
	return err;
}

int pandora_gpu_token_phys(int client, uint32_t token, uint64_t *pa, uint64_t *bytes);
int
pandora_gpu_token_phys(int client, uint32_t token, uint64_t *pa, uint64_t *bytes)
{
	int err = EINVAL;
	lck_mtx_lock(&gpu_lock);
	if (token >= 1 && token <= GPU_MAX_BOS) {
		struct gpu_bo *b = &gpu_bos[token - 1];
		if (b->used && b->client == client && b->leases) {
			*pa = gpu_pool_pa + b->off;
			*bytes = b->bytes;
			err = 0;
		}
	}
	lck_mtx_unlock(&gpu_lock);
	return err;
}

int pandora_gpu_bo_meta(int client, uint64_t handle, bool set, char *text, uint32_t *len);
int
pandora_gpu_bo_meta(int client, uint64_t handle, bool set, char *text, uint32_t *len)
{
	int err = 0;
	lck_mtx_lock(&gpu_lock);
	struct gpu_bo *b = gpu_bo_get(client, handle);
	if (!b || (set && *len > sizeof(b->meta))) {
		err = EINVAL;
	} else if (set) {
		memcpy(b->meta, text, *len);
		b->meta_len = *len;
	} else {
		memcpy(text, b->meta, b->meta_len);
		*len = b->meta_len;
	}
	lck_mtx_unlock(&gpu_lock);
	return err;
}

/* Each IB inside one of the client's readable mapped buffers, at most 0xfffff dwords. The IBs
 * run on BOTH when the first one starts with its own CP_THREAD_CONTROL (Turnip's tu_init_hw,
 * 0x70970001), else on BR: the myron driver found the A840 hangs with all jobs on BR and with
 * continuation jobs on BOTH. */
/* 0195: boot-arg pandora_gpu_flushall=1 brings back the flush of every imported page per submission. */
static bool
gpu_flush_all(void)
{
	static int on = -1;
	if (on < 0) {
		on = 0;
		(void)PE_parse_boot_argn("pandora_gpu_flushall", &on, sizeof(on));
		/* wuji: on whenever OwnedCoherent is offered without hardware coherence (gpu_hw_coherent). */
		if (gpu_coherent && !gpu_hw_coherent) {
			on = 1;
		}
	}
	return on != 0;
}

/* 0195: time in pandora_gpu_submit (lookups, ring room, flush, framing), a line per 500 submissions. */
static uint64_t gpu_stat_submits, gpu_stat_ns, gpu_stat_max_ns, gpu_stat_flushed, gpu_stat_ibs;
/* wuji B1 (P3): the SUBMIT time split, mach time summed over the 500: waiting for gpu_lock (fence-check traps, the IRQ path and
 * other clients hold it), the IB lookups, waiting for ring room, the flush walk; and how many BOs and 4 KiB entries the walk
 * looked at, and how many pmap_is_modified() calls it made. The rest (allocation, framing, ring writes) is avg minus these. */
static uint64_t gpu_stat_lock, gpu_stat_lookup, gpu_stat_ring, gpu_stat_flush, gpu_stat_bos, gpu_stat_entries, gpu_stat_looks;

/* 0198: the frequency governor's wait channel; a submission after 50 ms without one sets the kick and
 * wakes it (gpu_dcvs_thread boosts, as msm_devfreq_active does). */
static int gpu_dcvs_chan;
static uint32_t gpu_dcvs_kick;
static uint64_t gpu_last_submit_abs;

/*
 * 0326: post20's hang dump found no IB call in the IB1 the BR was in, yet the BR was in an IB2 at 0: the
 * memory of that IB1 no longer held what the CP had read. A submission whose IBs overlap an IB of a
 * submission still pending, other than the very same IB again (same address and size), means its
 * memory was written while the GPU could still read it: the first 40 such are logged. Under the lock.
 */
static uint32_t gpu_reuse_lines;
static uint64_t gpu_reuse_count, gpu_resubmit_count;

static void
gpu_reuse_check(int client, const uint64_t *ib, const uint32_t *dw, unsigned n)
{
	const volatile uint32_t *mem = (const volatile uint32_t *)(gpu_bufs[2].va + MEMPTRS_OFF);
	flush_dcache64((addr64_t)gpu_bufs[2].pa + MEMPTRS_OFF, 16, TRUE);
	const uint32_t retired = mem[1];
	for (uint32_t k = 0; k < GPU_HIST; k++) {
		const struct gpu_hist *h = &gpu_hist[k];
		if (!h->seq || (int32_t)(h->seq - retired) <= 0) {
			continue;
		}
		for (unsigned i = 0; i < n; i++) {
			const uint64_t a = ib[i], ae = a + (uint64_t)dw[i] * 4;
			for (uint32_t j = 0; j < h->nibs; j++) {
				const uint64_t b = h->ibs[j], be = b + (uint64_t)h->dws[j] * 4;
				if (a >= be || b >= ae) {
					continue;
				}
				if (a == b && dw[i] == h->dws[j]) {
					gpu_resubmit_count++;
					continue;
				}
				gpu_reuse_count++;
				if (gpu_reuse_lines < 40) {
					gpu_reuse_lines++;
					printf("[PUGPU] REUSE: fence %u client %d IB %u %llx+%u overlaps IB %u %llx+%u of fence %u "
					    "client %d, pending (retired %u); %llu overlaps, %llu same IBs again\n", gpu_seqno + 1,
					    client, i, (unsigned long long)a, dw[i], j, (unsigned long long)b, h->dws[j], h->seq,
					    h->client, retired, gpu_reuse_count, gpu_resubmit_count);
				}
			}
		}
	}
}

/*
 * 0327: post21: backboardd's submission was refused (an IB in no buffer of the client, kIOReturnBadArgument) and
 * its Metal device was lost; the hangs before fit IBs in freed buffers whose addresses had been given to new
 * ones, which the address check lets through. The user client hands over the handle Turnip has for each IB's
 * buffer (NativeAdrenoAbiSubmitBuffer.handle): a handle no longer live, or whose buffer is not mapped where the
 * IB is, is logged with what holds that address now and when the handle's buffer was freed. The first 24.
 */
static const struct gpu_bo *gpu_bo_at(uint64_t va, uint64_t len);
static uint32_t gpu_stale_lines;
static uint64_t gpu_stale_count;

void pandora_gpu_check_handles(int client, const uint64_t *handle, const uint64_t *iova, const uint64_t *bytes,
    unsigned n);
void
pandora_gpu_check_handles(int client, const uint64_t *handle, const uint64_t *iova, const uint64_t *bytes,
    unsigned n)
{
	lck_mtx_lock(&gpu_lock);
	for (unsigned i = 0; i < n; i++) {
		const struct gpu_bo *b = gpu_bo_get(client, handle[i]);
		if (b && b->iova && gpu_bo_holds(b, iova[i], bytes[i])) {
			continue;
		}
		gpu_stale_count++;
		if (gpu_stale_lines >= 24) {
			continue;
		}
		gpu_stale_lines++;
		char what[96], now[96], freed[96];
		if (b) {
			snprintf(what, sizeof(what), "live, mapped at %llx+%llx", (unsigned long long)b->iova,
			    (unsigned long long)b->bytes);
		} else {
			snprintf(what, sizeof(what), "not live");
		}
		const struct gpu_bo *at = gpu_bo_at(iova[i], bytes[i]);
		if (at) {
			snprintf(now, sizeof(now), "handle %llx (%s) %llx+%llx of client %d, mapped at fence %u",
			    (unsigned long long)(((uint64_t)at->gen << 32) | (uint64_t)(at - gpu_bos + 1)),
			    at->pages ? "import" : "pool", (unsigned long long)at->iova, (unsigned long long)at->bytes,
			    at->client, at->map_seq);
		} else {
			snprintf(now, sizeof(now), "no buffer");
		}
		snprintf(freed, sizeof(freed), "not among the last %u frees", GPU_FREED);
		for (uint32_t k = 1; k <= GPU_FREED && k <= gpu_freed_next; k++) {
			const struct gpu_freed *f = &gpu_freed[(gpu_freed_next - k) % GPU_FREED];
			if (f->handle == handle[i] && f->client == client) {
				uint64_t ns;
				absolutetime_to_nanoseconds(mach_absolute_time() - f->abs, &ns);
				snprintf(freed, sizeof(freed), "freed %llu ms ago at fence %u (%llx+%llx)",
				    ns / NSEC_PER_MSEC, f->seq, (unsigned long long)f->iova, (unsigned long long)f->bytes);
				break;
			}
		}
		printf("[PUGPU] STALE: client %d (%s) next fence %u IB %u of %u %llx+%llu: its handle %llx is %s; "
		    "the address is in %s; the handle was %s; %llu such IBs\n", client, gpu_clients[client].name,
		    gpu_seqno + 1, i, n, (unsigned long long)iova[i], (unsigned long long)bytes[i],
		    (unsigned long long)handle[i], what, now, freed, gpu_stale_count);
	}
	lck_mtx_unlock(&gpu_lock);
}

int pandora_gpu_submit(int client, const uint64_t *iova, const uint64_t *bytes, unsigned n, uint64_t *fence);
int
pandora_gpu_submit(int client, const uint64_t *iova, const uint64_t *bytes, unsigned n, uint64_t *fence)
{
	if (!n || n > GPU_MAX_IBS) {
		return EINVAL;
	}
	const uint64_t t0 = mach_absolute_time();
	/* Off the kernel stack: 128 IBs (0194). */
	uint64_t *ib = kalloc_data(n * sizeof(uint64_t), Z_WAITOK);
	uint32_t *dw = kalloc_data(n * sizeof(uint32_t), Z_WAITOK), first = 0;
	if (!ib || !dw) {
		kfree_data(ib, n * sizeof(uint64_t));
		kfree_data(dw, n * sizeof(uint32_t));
		return ENOMEM;
	}
	int err = 0;
	const uint64_t t_alloc = mach_absolute_time();
	lck_mtx_lock(&gpu_lock);
	const uint64_t t_locked = mach_absolute_time();
	unsigned hint = 0;   /* wuji: the previous IB's buffer, looked at first (IBs mostly share one) */
	for (unsigned i = 0; i < n && !err; i++) {
		err = EINVAL;
		if ((iova[i] & 3) || !bytes[i] || (bytes[i] & 3) || bytes[i] / 4 > 0xfffff) {
			break;
		}
		for (unsigned t = 0; t < GPU_MAX_BOS; t++) {
			const unsigned j = (hint + t) % GPU_MAX_BOS;
			struct gpu_bo *b = &gpu_bos[j];
			if (b->used && b->client == client && b->iova && (b->perm & 1) && gpu_bo_holds(b, iova[i], bytes[i])) {
				hint = j;
				if (i == 0 && !b->pages) {
					uint64_t pa = gpu_pool_pa + b->off + (iova[i] - b->iova);
					gpu_pool_sync(pa - gpu_pool_pa, 4, true);
					vm_offset_t fv = gpu_pool_map(pa - gpu_pool_pa, 4);
					first = fv ? *(const volatile uint32_t *)fv : 0;
					gpu_pool_unmap(fv, pa - gpu_pool_pa, 4);
				}
				ib[i] = iova[i];
				dw[i] = (uint32_t)(bytes[i] / 4);
				err = 0;
				break;
			}
		}
	}
	/* Room in the ring for the frame (at most ~110 dwords) and the IB packets. */
	const uint64_t t_looked = mach_absolute_time();
	const uint32_t size = (uint32_t)(gpu_bufs[0].bytes / 4), need = 128 + 4 * n;
	for (unsigned t = 0; !err; t++) {
		uint32_t rptr;
		if (gpu_ifpc_live) {
			/* The retired submission's last few dwords may still be unread: 64 to spare. */
			flush_dcache64((addr64_t)gpu_bufs[2].pa + MEMPTRS_OFF, 16, TRUE);
			const uint32_t done = ((const volatile uint32_t *)(gpu_bufs[2].va + MEMPTRS_OFF))[1], open = gpu_seqno - done;
			rptr = gpu_ring_end[done % GPU_RING_ENDS];
			if (open < GPU_RING_ENDS - 1 && ((rptr - ring_wptr - 1) & (size - 1)) >= need + 64) {
				break;
			}
		} else {
			rptr = gr(CP_RB_RPTR);
			if (((rptr - ring_wptr - 1) & (size - 1)) >= need) {
				break;
			}
		}
		if (t == 10000) {
			err = EBUSY;
		}
		delay(100);
	}
	const uint64_t t_room = mach_absolute_time();
	if (!err && gpu_flush_all()) {
		/* The client's imported buffers out of the CPU caches: their pages are the caller's
		 * cacheable memory, the GPU reads and writes them non-cacheably. 0195: only with
		 * pandora_gpu_flushall=1. NativeMetal already cleans and invalidates the surfaces each
		 * command buffer uses at commit and at completion (sys_dcache_flush, flushSurfaces); this
		 * loop went over every surface backboardd ever imported on every submission (bb21: 83
		 * surfaces, 27 ms from commit to completion for a 98-draw frame). */
		for (unsigned j = 0; j < GPU_MAX_BOS; j++) {
			struct gpu_bo *b = &gpu_bos[j];
			if (b->used && b->client == client && b->pages && b->iova) {
				ppnum_t seen = 0;   /* the last kernel page looked at (dirty-only mode) */
				gpu_stat_bos++;
				gpu_stat_entries += b->bytes >> 12;
				for (uint64_t k = 0; k < b->bytes >> 12; k++) {
					/* wuji: only RAM: the display's scanout (a no-map carve-out, gpu_nc_lo..hi) has no physmap
					 * address, and flushing it stopped the system (apfs-63). */
					const uint64_t pa = b->pages[k];
					if ((pa >= gpu_nc_lo && pa < gpu_nc_hi) || !pmap_valid_address(pa)) {
						continue;
					}
					/* wuji: only pages a CPU wrote since the last flush (the pmap's modified bit). apfs-71/72
					 * flushed 111 MiB at every submission, nearly all of it backboardd's GPU-drawn 15.6 MiB frames,
					 * with the little cores at 105 C, and both boots reset at 143 s. Off with wuji-gpu-flush-dirty=0.
					 * One look per kernel page: the bit is cleared first and then the whole page flushed, so a
					 * CPU write after the clear marks it again (before, the bit was cleared after its 4 KiB
					 * pieces were flushed, and a write in between was never flushed). */
					static int dirty_only = -1;
					if (dirty_only < 0) {
						dirty_only = 1;
						(void)PE_parse_boot_argn("wuji-gpu-flush-dirty", &dirty_only, sizeof(dirty_only));
					}
					const ppnum_t pn = (ppnum_t)(pa >> PAGE_SHIFT);
					const uint64_t base = pa & ~(uint64_t)PAGE_MASK;
					/* (a kernel page the scanout's range also covers: always, 4 KiB at a time, below) */
					if (dirty_only && !(base < gpu_nc_hi && base + PAGE_SIZE > gpu_nc_lo)) {
						if (pn == seen) {
							continue;   /* flushed (or found clean) just before */
						}
						seen = pn;
						gpu_stat_looks++;
						if (!pmap_is_modified(pn)) {
							continue;
						}
						pmap_clear_modify(pn);
						flush_dcache64((addr64_t)base, PAGE_SIZE, TRUE);
						gpu_stat_flushed += PAGE_SIZE;
						continue;
					}
					flush_dcache64((addr64_t)pa, 0x1000, TRUE);
					gpu_stat_flushed += 0x1000;
				}
			}
		}
	}
	const uint64_t t_flushed = mach_absolute_time();
	if (!err) {
		gpu_reuse_check(client, ib, dw, n);   /* 0326 */
		uint32_t thread = first == 0x70970001u ? 3 : 1;
		/* 0328: a change of submitting client is a context switch: as a6xx_set_pagetable() does whenever the
		 * context differs from the ring's last one, the submission starts with the context entry (BR/BV
		 * counters, on-chip timestamps, context state). Before, only a client's first submission had it, and
		 * backboardd and the posters took turns on the ring with each other's state (UniXNU Adreno740 8ef8b84
		 * found hangs from the same gap). Off with pandora_gpu_ctxsw=0. */
		static int ctxsw = -1, last = -1;
		if (ctxsw < 0) {
			ctxsw = 1;
			(void)PE_parse_boot_argn("pandora_gpu_ctxsw", &ctxsw, sizeof(ctxsw));
		}
		const bool reset = gpu_clients[client].reset || (ctxsw && last >= 0 && client != last);
		last = client;
		*fence = gpu_submit(ib, dw, n, thread, reset);
		__atomic_store_n(&gpu_submitted_seqno, (uint32_t)*fence, __ATOMIC_RELEASE);
		gpu_sub_abs[(uint32_t)*fence % GPU_HIST] = mach_absolute_time();     /* gpu-hyper: the frame-time rule */
		__atomic_store_n(&gpu_sub_seq[(uint32_t)*fence % GPU_HIST], (uint32_t)*fence, __ATOMIC_RELEASE);
		struct gpu_hist *h = &gpu_hist[(uint32_t)*fence % GPU_HIST];
		*h = (struct gpu_hist){ .seq = (uint32_t)*fence, .client = client, .thread = thread, .n = n,
			                .first = first, .ib0 = ib[0], .dw0 = dw[0], .ibn = ib[n - 1], .dwn = dw[n - 1] };
		h->nibs = MIN(n, GPU_HIST_IBS);
		for (unsigned i = 0; i < h->nibs; i++) {
			h->ibs[i] = ib[i];
			h->dws[i] = dw[i];
		}
		gpu_clients[client].submits++;
		gpu_clients[client].fence = (uint32_t)*fence;
		gpu_clients[client].reset = false;
		uint64_t gap;
		absolutetime_to_nanoseconds(t0 - gpu_last_submit_abs, &gap);
		if (gpu_last_submit_abs && gap >= 50ull * NSEC_PER_MSEC) {
			__atomic_store_n(&gpu_dcvs_kick, 1, __ATOMIC_RELAXED);
			thread_wakeup(&gpu_dcvs_chan);
		}
		gpu_last_submit_abs = t0;
		uint64_t ns;
		absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
		gpu_stat_ns += ns;
		gpu_stat_max_ns = MAX(gpu_stat_max_ns, ns);
		gpu_stat_ibs += n;
		gpu_stat_lock += t_locked - t_alloc;
		gpu_stat_lookup += t_looked - t_locked;
		gpu_stat_ring += t_room - t_looked;
		gpu_stat_flush += t_flushed - t_room;
		if (++gpu_stat_submits % 500 == 0) {
			/* wuji B1 (P3): "flushed" in KiB (MiB rounded every frame's few dirty pages down to 0) and the split above */
			uint64_t lock, lookup, ring, flush;
			absolutetime_to_nanoseconds(gpu_stat_lock, &lock);
			absolutetime_to_nanoseconds(gpu_stat_lookup, &lookup);
			absolutetime_to_nanoseconds(gpu_stat_ring, &ring);
			absolutetime_to_nanoseconds(gpu_stat_flush, &flush);
			GPU_LOG("[PUGPU] SUBMIT: %llu submissions, avg %llu us (lock wait %llu, lookup %llu, ring wait %llu, flush %llu), max %llu us, "
			    "%llu IBs each, flushed %llu KiB each; flush walk %llu BOs, %llu entries, %llu page looks each (flushall %d)\n",
			    gpu_stat_submits, gpu_stat_ns / 500 / 1000, lock / 500 / 1000, lookup / 500 / 1000, ring / 500 / 1000,
			    flush / 500 / 1000, gpu_stat_max_ns / 1000, gpu_stat_ibs / 500, gpu_stat_flushed / 500 >> 10, gpu_stat_bos / 500,
			    gpu_stat_entries / 500, gpu_stat_looks / 500, gpu_flush_all());
			wuji_gpu_irq_report(gpu_stat_submits);
			gpu_stat_ns = gpu_stat_max_ns = gpu_stat_flushed = gpu_stat_ibs = 0;
			gpu_stat_lock = gpu_stat_lookup = gpu_stat_ring = gpu_stat_flush = gpu_stat_bos = gpu_stat_entries = gpu_stat_looks = 0;
		}
	}
	lck_mtx_unlock(&gpu_lock);
	kfree_data(ib, n * sizeof(uint64_t));
	kfree_data(dw, n * sizeof(uint32_t));
	return err;
}

/* CP_ALWAYS_ON_COUNTER (A8XX 0x8e7, as the myron chip table has it). */
uint64_t pandora_gpu_timestamp(void);
uint64_t
pandora_gpu_timestamp(void)
{
	if (gpu_ifpc_live) {            /* gen8_read_alwayson: the GMU's copy, readable with GX off */
		uint32_t h = gmu_rd(GMU_AO_COUNTER_H), l = gmu_rd(GMU_AO_COUNTER_L);
		const uint32_t h2 = gmu_rd(GMU_AO_COUNTER_H);
		if (h2 != h) l = gmu_rd(GMU_AO_COUNTER_L);
		return ((uint64_t)h2 << 32) | l;
	}
	lck_mtx_lock(&gpu_lock);
	uint32_t hi = gr(0x8e8), lo = gr(0x8e7), hi2 = gr(0x8e8);
	if (hi2 != hi) {
		lo = gr(0x8e7);
	}
	lck_mtx_unlock(&gpu_lock);
	return ((uint64_t)hi2 << 32) | lo;
}

/* ---- level 15: the rest of a8xx hw_init, the state rendering needs ---------------------------- */

/*
 * Linux a8xx_gpu.c hw_init after what levels 10-11 already do, in its order: GPU busy counter
 * mask, GMEM range (64 MiB), UCHE trap and write-through bases, perf counters, UBWC
 * (a8xx_set_ubwc_config for kaanapali: UBWC 6.0, highest bank bit 16, swizzle levels 2+3),
 * bicubic weights, UCHE_CLIENT_PF, the A840 non-context list (a6xx_catalog.c a840_nonctxt_regs),
 * interface hang detection, CP register protection (a840_protect_regs), GMEM save/restore,
 * per-pipe CP interrupt and fault masks, the global masks, GMEM_PROTECT (after the zap, as
 * Linux), and hardware clock gating left off (GBIF_CX_CONFIG bit 0 cleared, Linux's
 * a8xx_set_hwcg(false)). Not done: the GMU power counters and the IFPC power-up list (no IFPC).
 * Offsets from a6xx.xml (domain A6XX, A8XX variants), each checked against gen8_reg.h.
 */
#define CP_APERTURE_PIPE(p)   ((uint32_t)(p) << 12)    /* PIPEID 12..15, slice 0 */
#define PIPE_NONE 0u
#define PIPE_BR   1u
#define PIPE_BV   2u

struct gpu_pipe_reg {
	uint32_t off, val, pipes;       /* pipes: BIT(PIPE_NONE) | BIT(PIPE_BR) | BIT(PIPE_BV) */
};

static const struct gpu_pipe_reg a840_nonctxt[] = {
	{ 0x00814, 0x00000101, 0x1 },   /* CP_SMMU_STREAM_ID_LPAC */
	{ 0x08702, 0x00000800, 0x6 },   /* GRAS_DBG_ECO_CNTL */
	{ 0x08600, 0x00200000, 0x6 },   /* GRAS_TSEFE_DBG_ECO_CNTL */
	{ 0x09e0a, 0x00000001, 0x6 },   /* PC_AUTO_VERTEX_STRIDE */
	{ 0x09e0d, 0x10010000, 0x6 },   /* PC_VIS_STREAM_CNTL */
	{ 0x09e64, 0x00000002, 0x6 },   /* PC_CONTEXT_SWITCH_STABILIZE_CNTL_1 */
	{ 0x09e50, 0x00000003, 0x6 },   /* PC_CHICKEN_BITS_1 */
	{ 0x09f20, 0x00000200, 0x6 },   /* PC_CHICKEN_BITS_2 */
	{ 0x09e22, 0x00500000, 0x6 },   /* PC_CHICKEN_BITS_3 */
	{ 0x09e23, 0x00500050, 0x6 },   /* PC_CHICKEN_BITS_4 */
	{ 0x08e01, 0x00000020, 0x6 },   /* RB_RBP_CNTL: dead draw merge off */
	{ 0x08e07, 0x00000068, 0x2 },   /* RB_CCU_CNTL */
	{ 0x08e06, 0x00002200, 0x2 },   /* RB_CCU_DBG_ECO_CNTL */
	{ 0x08e09, 0x12000000, 0x2 },   /* RB_GC_GMEM_PROTECT */
	{ 0x08f01, 0x00000007, 0x2 },   /* RB_RESOLVE_PREFETCH_CNTL */
	{ 0x08f02, 0x00004000, 0x2 },   /* RB_CMP_DBG_ECO_CNTL */
	{ 0x00440, 0x00000001, 0x1 },   /* RBBM_NC_MODE_CNTL */
	{ 0x005ec, 0x00000001, 0x1 },   /* RBBM_SLICE_NC_MODE_CNTL */
	{ 0x0007d, 0x70809060, 0x1 },   /* RBBM_POWER_UP_RESET_SW_OVERRIDE */
	{ 0x0007e, 0x30000000, 0x1 },   /* RBBM_POWER_UP_RESET_SW_BV_OVERRIDE */
	{ 0x00010, 0x00000030, 0x1 },   /* RBBM_WAIT_IDLE_CLOCKS_CNTL */
	{ 0x00011, 0x00000030, 0x1 },   /* RBBM_WAIT_IDLE_CLOCKS_CNTL2 */
	{ 0x0002f, 0x0fffffff, 0x1 },   /* RBBM_INTERFACE_HANG_INT_CNTL */
	{ 0x00008, 0x22122212, 0x1 },   /* RBBM_GBIF_CLIENT_QOS_CNTL */
	{ 0x0009d, 0x00000040, 0x1 },   /* RBBM_CGC_P2S_CNTL */
	{ 0x0ae03, 0x05000000, 0x1 },   /* SP_CHICKEN_BITS */
	{ 0x0ae05, 0x00000008, 0x1 },   /* SP_SS_CHICKEN_BITS_0 */
	{ 0x0ae09, 0x00c21800, 0x1 },   /* SP_CHICKEN_BITS_2 */
	{ 0x0ae0a, 0x00300000, 0x1 },   /* SP_CHICKEN_BITS_3 */
	{ 0x0ae0b, 0x00000002, 0x1 },   /* SP_CHICKEN_BITS_4 */
	{ 0x0ae0f, 0x0000003f, 0x1 },   /* SP_PERFCTR_SHADER_MASK */
	{ 0x0ae6c, 0x00004000, 0x1 },   /* SP_HLSQ_DBG_ECO_CNTL */
	{ 0x0ae73, 0x00020000, 0x1 },   /* SP_HLSQ_DBG_ECO_CNTL_1 */
	{ 0x0ae74, 0x01000000, 0x1 },   /* SP_HLSQ_DBG_ECO_CNTL_2 */
	{ 0x0ae76, 0x00000080, 0x1 },   /* SP_HLSQ_DBG_ECO_CNTL_3 */
	{ 0x0ae6b, 0x00000080, 0x1 },   /* SP_HLSQ_TIMEOUT_THRESHOLD_DP */
	{ 0x0ae6d, 0x0001ff00, 0x1 },   /* SP_READ_SEL */
	{ 0x0b600, 0x10100000, 0x1 },   /* TPL1_DBG_ECO_CNTL */
	{ 0x0b602, 0x04000720, 0x1 },   /* TPL1_DBG_ECO_CNTL1 */
	{ 0x00e01, 0x80080000, 0x1 },   /* UCHE_MODE_CNTL */
	{ 0x00f01, 0x00001000, 0x1 },   /* UCHE_CCHE_MODE_CNTL */
	{ 0x00f02, 0x00000800, 0x1 },   /* UCHE_CCHE_CACHE_WAYS */
	{ 0x00e12, 0x010240e0, 0x1 },   /* UCHE_GBIF_GX_CONFIG */
	{ 0x00e10, 0x00000020, 0x1 },   /* UCHE_VARB_IDLE_TIMEOUT */
	{ 0x0a600, 0x00008000, 0x6 },   /* VFD_DBG_ECO_CNTL */
	{ 0x0a639, 0x00500050, 0x6 },   /* VFD_CB_BV_THRESHOLD */
	{ 0x0a63a, 0x00600060, 0x6 },   /* VFD_CB_BR_THRESHOLD */
	{ 0x0a63b, 0x00200020, 0x6 },   /* VFD_CB_BUSY_REQ_CNT */
	{ 0x0a63c, 0x00000020, 0x6 },   /* VFD_CB_LP_REQ_CNT */
	{ 0x09741, 0x00000001, 0x6 },   /* VPC_FLATSHADE_MODE_CNTL */
};

/* A6XX_PROTECT_RDONLY / _NORDWR (a6xx_gpu.h): length - 1 in bits 18..31, register in 0..17. */
#define PROT_RO(r, l)  ((((uint32_t)(l) & 0x3fff) << 18) | ((uint32_t)(r) & 0x3ffff))
#define PROT_NA(r, l)  ((1u << 31) | PROT_RO(r, l))
static const uint32_t a840_protect[] = {
	PROT_RO(0x00008, 0x039b), PROT_RO(0x003b4, 0x008b), PROT_NA(0x00440, 0x001f),
	PROT_RO(0x00580, 0x005f), PROT_NA(0x005e0, 0x011f), PROT_RO(0x0074a, 0x0005),
	PROT_RO(0x00759, 0x001b), PROT_NA(0x00775, 0x000a), PROT_RO(0x00789, 0x0000),
	PROT_RO(0x0078c, 0x0013), PROT_NA(0x00800, 0x0029), PROT_NA(0x00837, 0x00af),
	PROT_RO(0x008e7, 0x00c9), PROT_NA(0x008ec, 0x00c3), PROT_NA(0x009b1, 0x0250),
	PROT_NA(0x00c07, 0x0008), PROT_RO(0x00ce0, 0x0001), PROT_RO(0x00df0, 0x0000),
	PROT_NA(0x00df1, 0x0000), PROT_NA(0x00e01, 0x0000), PROT_NA(0x00e03, 0x1fff),
	PROT_NA(0x03c00, 0x00c5), PROT_RO(0x03cc6, 0x0039), PROT_NA(0x03d00, 0x1fff),
	PROT_NA(0x08600, 0x01ff), PROT_NA(0x08e00, 0x00ff), PROT_RO(0x08f00, 0x0000),
	PROT_NA(0x08f01, 0x01be), PROT_NA(0x09600, 0x01ff), PROT_RO(0x0981a, 0x02e5),
	PROT_NA(0x09e00, 0x01ff), PROT_NA(0x0a600, 0x01ff), PROT_NA(0x0a82e, 0x0000),
	PROT_NA(0x0ae00, 0x0000), PROT_NA(0x0ae02, 0x0004), PROT_NA(0x0ae08, 0x0006),
	PROT_NA(0x0ae10, 0x00bf), PROT_RO(0x0aed0, 0x002f), PROT_NA(0x0af00, 0x027f),
	PROT_NA(0x0b600, 0x1fff), PROT_NA(0x0dc00, 0x1fff), PROT_RO(0x0fc00, 0x1fff),
	PROT_NA(0x18400, 0x003f), PROT_RO(0x18440, 0x013f), PROT_NA(0x18580, 0x1fff),
	PROT_NA(0x1b400, 0x1fff), PROT_NA(0x1f400, 0x0477), PROT_RO(0x1f878, 0x0507),
	PROT_NA(0x1f930, 0x0329), PROT_NA(0x1fd80, 0x1fff), PROT_NA(0x27800, 0x007f),
	PROT_RO(0x27880, 0x0385), PROT_NA(0x27882, 0x0009), PROT_NA(0x27c06, 0x0000),
};

static const uint32_t a8xx_bicubic[20] = {
	0x00000000, 0x3fe05ff4, 0x3fa0ebee, 0x3f5193ed, 0x3f0243f0, 0x00000000, 0x3fd093e8, 0x3f4133dc,
	0x3ea1dfdb, 0x3e0283e0, 0x0000ac2b, 0x0000f01d, 0x00114412, 0x0021980a, 0x0051ec05, 0x0000380e,
	0x3ff09001, 0x3fc10bfa, 0x3f9193f7, 0x3f7227f7,
};

static void
gw64(uint32_t dw, uint64_t v)
{
	gw(dw, (uint32_t)v);
	gw(dw + 1, (uint32_t)(v >> 32));
}

static void
gw_pipe(uint32_t pipe, uint32_t dw, uint32_t v)
{
	gw(CP_APERTURE_CNTL_HOST, CP_APERTURE_PIPE(pipe));
	gw(dw, v);
}

static uint32_t
gr_pipe(uint32_t pipe, uint32_t dw)
{
	gw(CP_APERTURE_CNTL_HOST, CP_APERTURE_PIPE(pipe));
	return gr(dw);
}

/* Under OOB GPU_SET, CP idle, out of secure mode (levels 10-11). */
static void
gpu_level15(void)
{
	const uint64_t gmem_min = 64ull << 20, trap = 0x1fffffffff000ull;
	gpu_step("hw_init rest: GMEM range, UCHE trap, UBWC, non-context list, protection, masks");
	gw(CP_APERTURE_CNTL_HOST, 0);
	gw(0x19e, 0xffffffff);                  /* RBBM_PERFCTR_GPU_BUSY_MASKED */
	gw64(0xf08, gmem_min);                  /* UCHE_CCHE_GC_GMEM_RANGE_MIN */
	gw64(0xae10, gmem_min);                 /* SP_HLSQ_GC_GMEM_RANGE_MIN */
	gw64(0xe08, trap);                      /* UCHE_TRAP_BASE */
	gw64(0xe06, trap);                      /* UCHE_WRITE_THRU_BASE */
	gw64(0xf06, trap);                      /* UCHE_CCHE_TRAP_BASE */
	gw64(0xf04, trap);                      /* UCHE_CCHE_WRITE_THRU_BASE */
	gw(0x460, 1);                           /* RBBM_PERFCTR_CNTL */
	gw(0x500, 1);                           /* RBBM_SLICE_PERFCTR_CNTL */
	gw(0x8d0, 1);                           /* CP_PERFCTR_CP_SEL(0): CP0 counts cycles */

	/* UBWC 6.0, hbb 16 - 13 = 3 (hi 0, lo 3), swizzle levels 2 and 3 on, version tag 5,
	 * yuvnotcomptofc, rgb565 predicator, amsbc; uavflagprd_inv 2; ubwc_mode 0. */
	gw_pipe(PIPE_BV, 0x8700, 0x60);         /* GRAS_NC_MODE_CNTL */
	gw_pipe(PIPE_BR, 0x8700, 0x60);
	gw_pipe(PIPE_BR, 0x8e08, 0x46);         /* RB_CCU_NC_MODE_CNTL */
	gw_pipe(PIPE_BR, 0x8f00, 0x28046);      /* RB_CMP_NC_MODE_CNTL */
	gw(CP_APERTURE_CNTL_HOST, 0);
	gw(0xae02, 0x26);                       /* SP_NC_MODE_CNTL */
	gw(0xb604, 0x06);                       /* TPL1_NC_MODE_CNTL */

	for (unsigned i = 0; i < 20; i++) {
		gw(0xb606 + i, a8xx_bicubic[i]);   /* TPL1_BICUBIC_WEIGHTS_TABLE(i) */
	}
	gw(0xe11, (1u << 7) | 1);               /* UCHE_CLIENT_PF */

	for (uint32_t pipe = PIPE_NONE; pipe <= PIPE_BV; pipe++) {
		gw(CP_APERTURE_CNTL_HOST, CP_APERTURE_PIPE(pipe));
		for (unsigned i = 0; i < sizeof(a840_nonctxt) / sizeof(a840_nonctxt[0]); i++) {
			if (a840_nonctxt[i].pipes & (1u << pipe)) {
				gw(a840_nonctxt[i].off, a840_nonctxt[i].val);
			}
		}
	}
	gw(CP_APERTURE_CNTL_HOST, 0);

	gw(0x2f, (1u << 30) | 0xcfffff);        /* RBBM_INTERFACE_HANG_INT_CNTL */
	gw(0x58f, 1u << 30);                    /* RBBM_SLICE_INTERFACE_HANG_INT_CNTL */

	/* a8xx_set_cp_protect: protection on, fault on violation, last span to the end. */
	const uint32_t cntl = 0xffff000b, n = sizeof(a840_protect) / sizeof(a840_protect[0]);
	gw_pipe(PIPE_BR, 0x84e, cntl);          /* CP_PROTECT_CNTL_PIPE */
	gw_pipe(PIPE_BV, 0x84e, cntl);
	gw(CP_APERTURE_CNTL_HOST, 0);
	for (unsigned i = 0; i < n; i++) {
		gw(0x850 + i, a840_protect[i]);     /* CP_PROTECT_GLOBAL(i) */
	}
	gw_pipe(PIPE_BR, 0x8af, a840_protect[n - 1]);  /* CP_PROTECT_PIPE(15) */
	gw_pipe(PIPE_BV, 0x8af, a840_protect[n - 1]);

	gw_pipe(PIPE_BR, 0x8e50, 1);            /* RB_CONTEXT_SWITCH_GMEM_SAVE_RESTORE_ENABLE */
	static const uint32_t pipes[] = { 1, 2, 4, 5, 6, 7 };
	for (unsigned i = 0; i < sizeof(pipes) / sizeof(pipes[0]); i++) {
		gw_pipe(pipes[i], 0x8b8, 0x7e83f7f);   /* CP_INTERRUPT_STATUS_MASK_PIPE */
		gw_pipe(pipes[i], 0x8b4, 0x77f);       /* CP_HW_FAULT_STATUS_MASK_PIPE */
	}
	gw(CP_APERTURE_CNTL_HOST, 0);
	gw(0x8b6, 0x7f007f);                    /* CP_INTERRUPT_STATUS_MASK_GLOBAL */
	gw(0x62, 0x33d283c2);                   /* RBBM_INT_0_MASK (A8XX_INT_MASK) */

	if (gpu_zap_ok) {
		gw_pipe(PIPE_BR, 0x8e09, 0x12000000);   /* RB_GC_GMEM_PROTECT, after the zap */
	}
	gw(CP_APERTURE_CNTL_HOST, 0);
	gw(0x3c00, gr(0x3c00) & ~1u);           /* GBIF_CX_CONFIG: clock gating stays off */

	/* Read back, one aperture at a time (argument order is unspecified in C). */
	uint32_t br_gras = gr_pipe(PIPE_BR, 0x8700), br_ccu = gr(0x8e08), br_cmp = gr(0x8f00);
	uint32_t br_prot = gr(0x84e), br_gmemp = gr(0x8e09);
	uint32_t bv_prot = gr_pipe(PIPE_BV, 0x84e);
	gw(CP_APERTURE_CNTL_HOST, 0);
	printf("[PUGPU]: hw_init rest: gmem min %08x%08x trap %08x%08x ubwc gras %x ccu %x cmp %x sp %x tpl1 %x\n",
	    gr(0xf09), gr(0xf08), gr(0xe09), gr(0xe08), br_gras, br_ccu, br_cmp, gr(0xae02), gr(0xb604));
	printf("[PUGPU]: hw_init rest: protect cntl br %08x bv %08x global[0] %08x [%u] %08x gmem_protect %08x "
	    "int masks %08x %08x uche_mode %08x gbif_cx %08x\n", br_prot, bv_prot, gr(0x850), n - 1, gr(0x850 + n - 1),
	    br_gmemp, gr(0x62), gr(0x8b6), gr(0xe01), gr(0x3c00));
}

static const uint32_t ifpc_regs[] __attribute__((section("__DATA_CONST,__const"))) = {
	0x440, 0x5ec, 0xae02, 0xae03, 0xae05, 0xae08, 0xae09, 0xae0a, 0xae0f, 0x500, 0x58f, 0xae6c, 0xae73, 0xae74, 0xae76,
	0xae12, 0xae13, 0x8b6, 0x850, 0x851, 0x852, 0x853, 0x854, 0x855, 0x856, 0x857, 0x858, 0x859, 0x85a, 0x85b, 0x85c,
	0x85d, 0x85e, 0x85f, 0x860, 0x861, 0x862, 0x863, 0x864, 0x865, 0x866, 0x867, 0x868, 0x869, 0x86a, 0x86b, 0x86c, 0x86d,
	0x86e, 0x86f, 0x870, 0x871, 0x872, 0x873, 0x874, 0x875, 0x876, 0x877, 0x878, 0x879, 0x87a, 0x87b, 0x87c, 0x87d, 0x87e,
	0x87f, 0x880, 0x881, 0x882, 0x883, 0x884, 0x88f,
};
static const uint32_t ifpc_preempt_regs[] __attribute__((section("__DATA_CONST,__const"))) = {
	0xae6b, 0xae6d, 0xe01, 0xe10, 0xe12, 0xf01, 0xf02, 0xe04, 0xf08, 0xf09, 0xf0a, 0xf0b, 0xf06, 0xf07, 0xf04, 0xf05,
	0xe16, 0xe06, 0xe07, 0xe08, 0xe09, 0xe11, 0x8f00, 0xae10, 0xae11, 0xb604, 0xb600, 0xb602, 0xb606, 0xb607, 0xb608,
	0xb609, 0xb60a, 0xb60b, 0xb60c, 0xb60d, 0xb60e, 0xb60f, 0xb610, 0xb611, 0xb612, 0xb613, 0xb614, 0xb615, 0xb616,
	0xb617, 0xb618, 0xb619,
};
static const struct { uint32_t off, pipes; } ifpc_pipe_regs[] __attribute__((section("__DATA_CONST,__const"))) = {
	{ 0x8600, 0x6 }, { 0x8700, 0x6 }, { 0x8702, 0x6 }, { 0x9e0a, 0x6 }, { 0x9e50, 0x6 }, { 0x9f20, 0x6 }, { 0x9e22, 0x6 },
	{ 0x9e23, 0x6 }, { 0x9e64, 0x6 }, { 0x9e0d, 0x6 }, { 0x8e07, 0x2 }, { 0x8e06, 0x2 }, { 0x8e08, 0x2 }, { 0x8f00, 0x2 },
	{ 0x8e01, 0x6 }, { 0x8f01, 0x2 }, { 0x8e04, 0x6 }, { 0x8f02, 0x2 }, { 0xa600, 0x6 }, { 0xa639, 0x6 }, { 0xa63a, 0x6 },
	{ 0xa63b, 0x6 }, { 0xa63c, 0x6 }, { 0x9741, 0x6 }, { 0x8b4, 0xfe }, { 0x8b8, 0xfe }, { 0x84e, 0xe }, { 0x8af, 0xe },
	{ 0x8e09, 0x2 }, { 0x8e0a, 0x2 }, { 0x8e50, 0x2 },
};
#define IFPC_LIST_OFF   0x800u          /* in scratch: the address CP_ME_INIT got (level 10) */
#define IFPC_LIST_BYTES 0x800u

/*
 * gen8_patch_pwrup_reglist (KGSL, gen8_2_0 lists; upstream a8xx_patch_pwrup_reglist): what the SQE writes back when GX comes on
 * again. struct cpu_gpu_lock { gpu_req, cpu_req, turn, u8 ifpc_len, u8 preemption_len, u16 dynamic_len }, then pairs (register,
 * value), then triplets (aperture, register, value). Then the OOB of the bring-up goes and the GMU may turn GX off.
 */
static void
gpu_ifpc_start(void)
{
	if (!gpu_oob_held) return;
	lck_mtx_lock(&gpu_lock);
	const bool trace = (gpu_pm() & WG_PM_TRACE) != 0;
	uint32_t *l = (uint32_t *)(gpu_bufs[2].va + IFPC_LIST_OFF), *d = l + 4, dyn = 0;
	if (trace) { GPU_LOG("[PUGPU] IFPC: 1 reading the global lists\n"); gpu_sleep(2500); }
	const uint32_t n1 = sizeof(ifpc_regs) / 4, n2 = sizeof(ifpc_preempt_regs) / 4;
	gw(CP_APERTURE_CNTL_HOST, 0);
	for (uint32_t i = 0; i < n1; i++) { *d++ = ifpc_regs[i]; *d++ = gr(ifpc_regs[i]); }
	for (uint32_t i = 0; i < n2; i++) { *d++ = ifpc_preempt_regs[i]; *d++ = gr(ifpc_preempt_regs[i]); }
	if (trace) { GPU_LOG("[PUGPU] IFPC: 2 reading the pipe lists\n"); gpu_sleep(2500); }
	for (uint32_t pipe = 1; pipe <= 7; pipe++) {
		if (pipe == 3) continue;        /* no LPAC here */
		for (uint32_t i = 0; i < sizeof(ifpc_pipe_regs) / sizeof(ifpc_pipe_regs[0]); i++) {
			if (!(ifpc_pipe_regs[i].pipes & (1u << pipe))) continue;
			*d++ = pipe << 12; *d++ = ifpc_pipe_regs[i].off; *d++ = gr_pipe(pipe, ifpc_pipe_regs[i].off);
			dyn++;
		}
	}
	gw(CP_APERTURE_CNTL_HOST, 0);
	l[0] = l[1] = l[2] = 0;
	l[3] = n1 | (n2 << 8) | (dyn << 16);
	const uint32_t bytes = (uint32_t)((uintptr_t)d - (uintptr_t)l);
	clean_dcache64((addr64_t)gpu_bufs[2].pa + IFPC_LIST_OFF, IFPC_LIST_BYTES, TRUE);
	__asm__ volatile ("dsb sy" ::: "memory");
	const uint32_t cp = gr(0x8e7), ao = gmu_rd(GMU_AO_COUNTER_L);
	GPU_LOG("[PUGPU] IFPC: restore list %u + %u pairs, %u triplets, %u bytes; always-on cp %08x gmu %08x; releasing GX\n", n1, n2, dyn,
	    bytes, cp, ao);
	if (bytes > IFPC_LIST_BYTES) panic("wuji: IFPC list of %u bytes", bytes);
	lck_grp_init(&gpu_gx_grp, "wuji-gpu-gx", LCK_GRP_ATTR_NULL);
	lck_mtx_init(&gpu_gx_lock, &gpu_gx_grp, LCK_ATTR_NULL);
	__atomic_store_n(&gpu_ifpc_live, true, __ATOMIC_SEQ_CST);
	gpu_oob_held = false;
	GPU_LOG("[PUGPU] IFPC: always-on clocks rscc_xo %08x cxo %08x rscc_hub %08x hub %08x\n", gpu_rd(gpu_cc, 0x9004),
	    gpu_rd(gpu_cc, 0x9008), gpu_rd(gpu_cc, 0x93e8), gpu_rd(gpu_cc, 0x93ec));
	if (gpu_pm() & WG_PM_NOIRQ) {
		extern int armcpu_spi_mask(uint32_t, bool) __attribute__((weak_import));
		GPU_LOG("[PUGPU] IFPC: GPU interrupt masked -> %d\n", armcpu_spi_mask ? armcpu_spi_mask(332, true) : -1);
		pandora_gpu_irq_refuse();
	}
	if (gpu_pm() & WG_PM_RAILS) {
		extern int wuji_rpmh_arc(const char *, uint32_t, uint32_t *);
		extern int wuji_rpmh_write(const uint32_t *, const uint32_t *, unsigned, unsigned *);
		uint32_t a[4], v[4], cxi = 0, mxi = 0;
		const unsigned n = MIN(gpu_top_bcms, 4u);
		for (unsigned j = 0; j < n; j++) { a[j] = gpu_top_bcm[j][0]; v[j] = gpu_top_bcm[j][1]; }
		const int m = wuji_rpmh_arc("mx.lvl", 0x180, &mxi), c = wuji_rpmh_arc("cx.lvl", 0x180, &cxi);
		const int b = n ? wuji_rpmh_write(a, v, n, NULL) : -1;
		GPU_LOG("[PUGPU] IFPC: apps votes mx %u -> %d, cx %u -> %d, %u bandwidth commands -> %d\n", mxi, m, cxi, c, n, b);
	}
	if (trace) {
		static const uint32_t hold_us[] = { 1000, 5000, 50000 };
		for (uint32_t k = 0; k < sizeof(hold_us) / 4; k++) {
			GPU_LOG("[PUGPU] IFPC: release %u: GX free for %u us; irqs %llu fenced %llu\n", k, hold_us[k],
			    (unsigned long long)gpu_irq_count, (unsigned long long)gpu_irq_fenced);
			gpu_sleep(2500);
			gmu_wr(GMU_HOST2GMU_INTR_SET, 1u << 31);
			uint32_t p = 0, r = 0, f = 0, off_us = 0;
			for (uint32_t us = 0; us < MIN(hold_us[k], 5000u); us += 50) {
				delay(50);
				p = gmu_rd(GMU_PWR_CLK_STATUS); r = gmu_rd(0x1f7e9); f = gmu_rd(GMU_AO_AHB_FENCE_CTRL);
				if (!off_us && p) off_us = us + 50;
			}
			if (hold_us[k] > 5000) gpu_sleep(hold_us[k] / 1000);
			p = gmu_rd(GMU_PWR_CLK_STATUS); r = gmu_rd(0x1f7e9); f = gmu_rd(GMU_AO_AHB_FENCE_CTRL);
			/* Logged before the wake-up: a tablet lost here died of the collapse, one lost after it of the power-up. */
			GPU_LOG("[PUGPU] IFPC: release %u: GX still free: pwr_clk %08x rpmh %08x fence %08x (first change %u us)\n", k, p, r,
			    f, off_us);
			gpu_sleep(2500);
			GPU_LOG("[PUGPU] IFPC: release %u: asking for GX\n", k);
			gpu_sleep(2500);
			const bool on = gpu_oob_request();
			const uint32_t p2 = gmu_rd(GMU_PWR_CLK_STATUS), f2 = gmu_rd(GMU_AO_AHB_FENCE_CTRL);
			GPU_LOG("[PUGPU] IFPC: release %u: before pwr_clk %08x rpmh %08x fence %08x (first change %u us); OOB %s pwr_clk %08x fence %08x\n",
			    k, p, r, f, off_us, on ? "acked" : "NOT acked", p2, f2);
			gpu_sleep(2500);
			if (!on) panic("wuji: IFPC OOB lost");
			uint32_t bad = 0;
			for (uint32_t i = 0; i < n1 + n2; i++) {
				const uint32_t v = gr(l[4 + 2 * i]);
				if (v != l[5 + 2 * i] && bad++ < 8) GPU_LOG("[PUGPU] IFPC: register %05x is %08x, was %08x\n", l[4 + 2 * i], v, l[5 + 2 * i]);
			}
			GPU_LOG("[PUGPU] IFPC: release %u: %u of %u registers differ; rptr %u wptr %u\n", k, bad, n1 + n2, gr(CP_RB_RPTR), gr(CP_RB_WPTR));
		}
	}
	gmu_wr(GMU_HOST2GMU_INTR_SET, 1u << 31);
	lck_mtx_unlock(&gpu_lock);
}
_Static_assert(16 + 8 * (sizeof(ifpc_regs) + sizeof(ifpc_preempt_regs)) / 4 < IFPC_LIST_BYTES, "IFPC list");

/* Level 14: hold OOB GPU_SET, open the user interface, and use it once from the kernel the way
 * the user client will: a buffer, mapped at the window start, an IB in it, submit, wait, free.
 * With level 15 asked for, the rest of hw_init comes first, before any client can open. */
static bool
gpu_level14(bool rest)
{
	bool ok;
	ok = gpu_oob_up();
	if (!ok) {
		printf("[PUGPU]: OOB GPU_SET NOT ACKED\n");
		return false;
	}
	if (rest) {
		gpu_level15();
	}
	/* a8xx_gpu_get_slice_info: the chip id user space sees carries the enabled slice count in
	 * bits 4..7 (CX_MISC_SLICE_ENABLE_FINAL, max_slices 3 for A840); Mesa's table has 0x44050a31. */
	uint32_t slices = gpu_rd(gpu_gmu, 0x03d9e000u + 0x87u * 4 - GMU_PA) & 7u;
	gpu_chip_id = 0x44050a01u | ((uint32_t)__builtin_popcount(slices) << 4);
	printf("[PUGPU]: slice mask %x, chip id %08x\n", slices, gpu_chip_id);
	gpu_ready = true;
	gpu_irq_start();   /* 0216: when PandoraAdrenoGpu already registered the line */
	gpu_step("user interface: kernel self-test through it");
	int c = pandora_gpu_open();
	uint64_t h = 0, ws = 0, wsz = 0, fence = 0;
	int err = c < 0 ? ENXIO : pandora_gpu_bo_alloc(c, 0x10000, 12, &h);
	if (!err) {
		pandora_gpu_window(c, &ws, &wsz);
		err = pandora_gpu_bo_map(c, h, ws, 3);
	}
	printf("[PUGPU]: self-test client %d window %#llx+%#llx buffer %#llx -> %d\n", c, ws, wsz, h, err);
	bool good = false;
	if (!err) {
		const uint64_t boff = gpu_bos[(uint32_t)h - 1].off;
		vm_offset_t va = gpu_pool_map(boff, 0x10000);
		uint32_t *ib = (uint32_t *)va;
		ib[0] = pkt7(0x3d, 3);
		ib[1] = (uint32_t)(ws + 0x8000);
		ib[2] = (uint32_t)((ws + 0x8000) >> 32);
		ib[3] = 0x14141414;
		gpu_pool_sync(gpu_bos[(uint32_t)h - 1].off, 16, false);
		const uint64_t ibva = ws, ibbytes = 16;
		err = pandora_gpu_submit(c, &ibva, &ibbytes, 1, &fence);
		int w = err ? err : pandora_gpu_wait(fence, 1000000000ull);
		gpu_pool_sync(gpu_bos[(uint32_t)h - 1].off + 0x8000, 64, true);
		uint32_t v = *(const volatile uint32_t *)(va + 0x8000);
		good = !err && !w && v == 0x14141414;
		gpu_pool_unmap(va, boff, 0x10000);
		printf("[PUGPU]: self-test submit -> %d fence %llu wait -> %d, word %08x; timestamp %llu\n",
		    err, fence, w, v, pandora_gpu_timestamp());
		(void)ring_idle(10);
	}
	if (c >= 0) {
		int f = h ? pandora_gpu_bo_free(c, h) : 0;
		printf("[PUGPU]: self-test free -> %d\n", f);
		pandora_gpu_close(c);
	}
	if (good && rest) gpu_ifpc_start();
	return good;
}

/*
 * Patch 0193: the last GPU_HIST submissions (pandora_gpu_submit), and a dump of the CP when the
 * ring timestamp stops short of the last fence issued (bb19: backboardd froze, its waits timed
 * out until the end, and the log ring had no room left for what the GPU was doing).
 */
/* 0194: the dwords of an IB around where the CP fetches (INIT - REM dwords in; it fetches ahead
 * of what it runs), from the pool buffer that holds it. Under the lock. */
static void
gpu_hang_ib(const char *tag, uint64_t base, uint32_t init, uint32_t rem)
{
	if (!base || rem > init) {
		return;
	}
	const uint32_t at = init - rem, from = at > 40 ? at - 40 : 0, to = MIN(init, at + 8);
	for (unsigned j = 0; j < GPU_MAX_BOS; j++) {
		const struct gpu_bo *b = &gpu_bos[j];
		if (!b->used || !b->iova || b->pages || base < b->iova || base + (uint64_t)to * 4 > b->iova + b->bytes) {
			continue;
		}
		const uint64_t off = b->off + (base - b->iova) + (uint64_t)from * 4, len = (uint64_t)(to - from) * 4;
		gpu_pool_sync(off, len, true);
		vm_offset_t va = gpu_pool_map(off, len);
		if (!va) {
			return;
		}
		for (uint32_t i = from; i < to; i += 8) {
			char line[128];
			int n = snprintf(line, sizeof(line), "[PUGPU] HANG: %s +%u:", tag, i);
			for (uint32_t k = i; k < MIN(to, i + 8) && n > 0 && n < (int)sizeof(line); k++) {
				n += snprintf(line + n, sizeof(line) - n, "%s%08x", k == at ? " >" : " ",
				    ((const volatile uint32_t *)va)[k - from]);
			}
			printf("%s\n", line);
		}
		gpu_pool_unmap(va, off, len);
		return;
	}
	printf("[PUGPU] HANG: %s %llx not in a pool buffer\n", tag, (unsigned long long)base);
}

/* 0325: the GPU page table's leaf for VA, 0 when there is none. */
static uint64_t
smmu_leaf(struct smmu_ctx *c, uint64_t va)
{
	uint64_t pool = c->tables.root_physical;
	unsigned in = c->tcfg.input_bits, start = c->tables.start_level;
	if (va >= (1ull << in)) {
		return 0;
	}
	uint64_t *t = (uint64_t *)c->tva;
	for (unsigned level = start; level < 3 && t; level++) {
		unsigned shift = 39 - 9 * level, width = level == start ? in - shift : 9;
		uint64_t e = t[(va >> shift) & ((1u << width) - 1)];
		t = e ? (uint64_t *)(c->tva + ((e & 0xfffffffff000ull) - pool)) : NULL;
	}
	return t ? t[(va >> 12) & 511] : 0;
}

/* 0325: the mapped buffer that holds [va, va + len), NULL when none does. */
static const struct gpu_bo *
gpu_bo_at(uint64_t va, uint64_t len)
{
	for (unsigned j = 0; j < GPU_MAX_BOS; j++) {
		const struct gpu_bo *b = &gpu_bos[j];
		if (b->used && b->iova && gpu_bo_holds(b, va, len)) {
			return b;
		}
	}
	return NULL;
}

/*
 * 0325: post15, post18 and post19 hung the same way: the BR in an IB2 at an address without its upper
 * half (0xed42000, 0, 0x5362000; the client windows start at 4 GiB), an SMMU fault on it, then an opcode
 * error (CP_INTERRUPT_STATUS_PIPE bit 8). This walks the whole IB1 as it is in memory now and lists its
 * CP_INDIRECT_BUFFER (0x3f) and CP_INDIRECT_BUFFER_CHAIN (0x57) packets, and the CP_SET_DRAW_STATE
 * (0x43) groups whose address is in no buffer or has the low half the CP took. If the packet there has
 * the address the CP took, its writer put it there; if it has the full address, the CP read something
 * else than what the memory holds now. Also the GPU page table's leaf for the IB1 next to the pool page
 * its buffer has, and the first dwords at the CP's IB2 address with the IB1's upper half.
 * QUIET (0326, the IBs of the stuck submission): only the calls in no buffer or at the CP's IB2, and the
 * summary only when there are some. Returns how many such there were.
 */
static uint32_t
gpu_hang_walk(const char *name, uint64_t base, uint32_t init, uint64_t cp_ib2, bool quiet)
{
	const struct gpu_bo *b = base && init ? gpu_bo_at(base, (uint64_t)init * 4) : NULL;
	if (!b || b->pages || init > (1u << 20)) {
		printf("[PUGPU] HANG: %s IB1 walk: %llx+%u is in no pool buffer\n", name, (unsigned long long)base, init);
		return 1;
	}
	const uint64_t off = b->off + (base - b->iova), len = (uint64_t)init * 4;
	if (!quiet) {
		printf("[PUGPU] HANG: %s IB1 walk: %llx+%u in buffer %llx+%llx of client %d mapped at fence %u; "
		    "page table %llx, pool page %llx\n", name, (unsigned long long)base, init, (unsigned long long)b->iova,
		    (unsigned long long)b->bytes, b->client, b->map_seq,
		    (unsigned long long)(smmu_leaf(&gpu_smmu, base) & 0xfffffffff000ull),
		    (unsigned long long)((gpu_pool_pa + off) & ~0xfffull));
	}
	gpu_pool_sync(off, len, true);
	vm_offset_t va = gpu_pool_map(off, len);
	if (!va) {
		return 0;
	}
	const volatile uint32_t *p = (const volatile uint32_t *)va;
	uint32_t calls = 0, groups = 0, outside = 0, hits = 0, lines = 0, i = 0;
	while (i < init) {
		const uint32_t h = p[i], type = h >> 28, op = (h >> 16) & 0x7f;
		const uint32_t cnt = type == 7 ? (h & 0x3fff) : type == 4 ? (h & 0x7f) : UINT32_MAX;
		if (cnt == UINT32_MAX || i + 1 + cnt > init) {
			printf("[PUGPU] HANG: %s IB1 walk: no packet at +%u (%08x)\n", name, i, h);
			break;
		}
		if (type == 7 && (op == 0x3f || op == 0x57) && cnt >= 3) {
			const uint64_t a = p[i + 1] | ((uint64_t)p[i + 2] << 32);
			const uint32_t sz = p[i + 3] & 0xfffff;
			const bool in = gpu_bo_at(a, (uint64_t)MAX(sz, 1u) * 4) != NULL, hit = (uint32_t)a == (uint32_t)cp_ib2;
			calls++;
			outside += !in;
			hits += hit;
			if (lines < 32 && ((!quiet && lines < 16) || !in || hit)) {
				lines++;
				printf("[PUGPU] HANG: %s IB1 +%u: %s %llx+%u%s%s\n", name, i, op == 0x3f ? "IB" : "IB chain",
				    (unsigned long long)a, sz, in ? "" : " in no buffer", hit ? " <- the CP's IB2" : "");
			}
		} else if (type == 7 && op == 0x43) {
			for (uint32_t g = 0; g + 3 <= cnt; g += 3) {
				const uint32_t d = p[i + 1 + g];
				const uint64_t a = p[i + 2 + g] | ((uint64_t)p[i + 3 + g] << 32);
				if ((d & 0xffff) == 0 || (d & (3u << 17))) {   /* empty, DISABLE, DISABLE_ALL_GROUPS */
					continue;
				}
				const bool in = gpu_bo_at(a, (uint64_t)(d & 0xffff) * 4) != NULL, hit = (uint32_t)a == (uint32_t)cp_ib2;
				groups++;
				outside += !in;
				hits += hit;
				if (lines < 32 && (!in || hit)) {
					lines++;
					printf("[PUGPU] HANG: %s IB1 +%u: draw state group %u %llx+%u flags %x%s%s\n", name, i,
					    (d >> 24) & 0x3f, (unsigned long long)a, d & 0xffff, (d >> 16) & 0xff,
					    in ? "" : " in no buffer", hit ? " <- the CP's IB2" : "");
				}
			}
		}
		i += 1 + cnt;
	}
	gpu_pool_unmap(va, off, len);
	if (quiet && !outside && !hits && i == init) {
		return 0;
	}
	printf("[PUGPU] HANG: %s IB1 walk: %u dwords read, %u IB calls, %u draw state groups, %u in no buffer\n",
	    name, i, calls, groups, outside);
	if (quiet) {
		return outside + hits + (i != init);
	}
	const uint64_t full = (base & ~0xffffffffull) | (uint32_t)cp_ib2;
	const struct gpu_bo *t = cp_ib2 >> 32 ? NULL : gpu_bo_at(full, 32);
	if (t && !t->pages) {
		const uint64_t toff = t->off + (full - t->iova);
		gpu_pool_sync(toff, 32, true);
		vm_offset_t tva = gpu_pool_map(toff, 32);
		if (tva) {
			const volatile uint32_t *q = (const volatile uint32_t *)tva;
			printf("[PUGPU] HANG: %s IB2 %llx with the IB1's upper half, in buffer %llx+%llx of client %d: "
			    "%08x %08x %08x %08x %08x %08x %08x %08x\n", name, (unsigned long long)full,
			    (unsigned long long)t->iova, (unsigned long long)t->bytes, t->client, q[0], q[1], q[2], q[3], q[4],
			    q[5], q[6], q[7]);
			gpu_pool_unmap(tva, toff, 32);
		}
	} else if (cp_ib2 && !(cp_ib2 >> 32)) {
		printf("[PUGPU] HANG: %s IB2 %llx with the IB1's upper half is in no pool buffer\n", name,
		    (unsigned long long)full);
	}
	return outside + hits;
}

static void
gpu_hang_dump(uint32_t ring)
{
	if (!gpu_gx_get()) return;
	printf("[PUGPU] HANG: ring timestamp %u, issued %u, rbbm %08x int0 %08x cp int %08x "
	    "rptr %u rptr bv %u wptr %u\n", ring, gpu_seqno, gr(RBBM_STATUS_A8XX), gr(RBBM_INT_0_STATUS),
	    gr(CP_INTERRUPT_STATUS_GLOBAL), gr(CP_RB_RPTR), gr(CP_RB_RPTR_BV), ring_wptr);
	uint64_t br_ib1 = 0, br_ib2 = 0;
	uint32_t br_ib1_dw = 0;
	for (uint32_t pipe = 1; pipe <= 2; pipe++) {
		gw(CP_APERTURE_CNTL_HOST, CP_APERTURE_PIPE(pipe));
		printf("[PUGPU] HANG: %s IB1 base %08x%08x rem %08x init %08x hw fault %08x int %08x sqe %08x\n",
		    pipe == 1 ? "BR" : "BV", gr(CP_IB1_BASE_PIPE + 1), gr(CP_IB1_BASE_PIPE),
		    gr(CP_IB1_REM_SIZE_PIPE), gr(CP_IB1_INIT_SIZE_PIPE), gr(CP_HW_FAULT_STATUS_PIPE),
		    gr(CP_INTERRUPT_STATUS_PIPE), gr(CP_SQE_STATUS_PIPE));
		/* 0194: IB2 and IB3 (a6xx.xml A8XX: CP_IB2_BASE 0x904, REM 0x906, INIT 0x907, CP_IB3_BASE 0x908),
		 * then the commands each level fetches. */
		const uint64_t ib1 = ((uint64_t)gr(CP_IB1_BASE_PIPE + 1) << 32) | gr(CP_IB1_BASE_PIPE);
		const uint64_t ib2 = ((uint64_t)gr(CP_IB2_BASE_PIPE + 1) << 32) | gr(CP_IB2_BASE_PIPE);
		const uint64_t ib3 = ((uint64_t)gr(CP_IB3_BASE_PIPE + 1) << 32) | gr(CP_IB3_BASE_PIPE);
		const uint32_t r1 = gr(CP_IB1_REM_SIZE_PIPE), i1 = gr(CP_IB1_INIT_SIZE_PIPE);
		const uint32_t r2 = gr(CP_IB2_REM_SIZE_PIPE), i2 = gr(CP_IB2_INIT_SIZE_PIPE);
		const char *name = pipe == 1 ? "BR" : "BV";
		/* 0326: draw state (SDS) execution, CP_SDS_BASE 0x90c, REM 0x90e, INIT 0x90f (a6xx.xml A8XX). */
		const uint64_t sds = ((uint64_t)gr(0x90d) << 32) | gr(0x90c);
		printf("[PUGPU] HANG: %s IB2 base %llx rem %08x init %08x IB3 base %llx SDS base %llx rem %08x init %08x\n",
		    name, (unsigned long long)ib2, r2, i2, (unsigned long long)ib3, (unsigned long long)sds, gr(0x90e),
		    gr(0x90f));
		if (pipe == 1) {
			br_ib1 = ib1;
			br_ib1_dw = i1;
			br_ib2 = ib2;
		}
		char tag[16];
		snprintf(tag, sizeof(tag), "%s IB1", name);
		gpu_hang_ib(tag, ib1, i1, r1);
		snprintf(tag, sizeof(tag), "%s IB2", name);
		gpu_hang_ib(tag, ib2, i2, r2);
		(void)gpu_hang_walk(name, ib1, i1, ib2, false);   /* 0325 */
	}
	gw(CP_APERTURE_CNTL_HOST, 0);
	/* 0326: the submissions that had the BR's IB1 among their IBs, and every IB of the first one pending
	 * walked for calls in no buffer or at the BR's IB2. */
	for (uint32_t k = 0; k < GPU_HIST; k++) {
		const struct gpu_hist *h = &gpu_hist[(gpu_seqno + 1 + k) % GPU_HIST];
		for (uint32_t j = 0; h->seq && br_ib1 && j < h->nibs; j++) {
			if (br_ib1 < h->ibs[j] + (uint64_t)h->dws[j] * 4 && h->ibs[j] < br_ib1 + (uint64_t)br_ib1_dw * 4) {
				printf("[PUGPU] HANG: BR IB1 %llx+%u is IB %u %llx+%u of fence %u%s client %d\n",
				    (unsigned long long)br_ib1, br_ib1_dw, j, (unsigned long long)h->ibs[j], h->dws[j], h->seq,
				    (int32_t)(h->seq - ring) > 0 ? " (pending)" : "", h->client);
			}
		}
	}
	const struct gpu_hist *stuck = &gpu_hist[(ring + 1) % GPU_HIST];
	if (stuck->seq == ring + 1) {
		uint32_t found = 0;
		for (uint32_t j = 0; j < stuck->nibs; j++) {
			char tag[32];
			snprintf(tag, sizeof(tag), "fence %u IB %u", stuck->seq, j);
			found += gpu_hang_walk(tag, stuck->ibs[j], stuck->dws[j], br_ib2, true);
		}
		printf("[PUGPU] HANG: fence %u: %u of %u IBs walked, %u calls in no buffer or at the BR's IB2; "
		    "%llu overlaps with pending IBs, %llu same IBs again since boot\n", stuck->seq, stuck->nibs, stuck->n,
		    found, gpu_reuse_count, gpu_resubmit_count);
	}
	for (uint32_t k = 0; k < GPU_HIST; k++) {
		const struct gpu_hist *h = &gpu_hist[(gpu_seqno + 1 + k) % GPU_HIST];
		if (h->seq) {
			printf("[PUGPU] HANG: fence %u%s client %d thread %u ibs %u first %08x ib0 %llx+%u ibn %llx+%u\n",
			    h->seq, (int32_t)(h->seq - ring) > 0 ? " (pending)" : "", h->client, h->thread, h->n,
			    h->first, (unsigned long long)h->ib0, h->dw0, (unsigned long long)h->ibn, h->dwn);
		}
	}
	gpu_gx_put();
}

/*
 * Patch 0189, with pandora_gpu_metal=1: every 5 s for 10 minutes (0190), what each client has done
 * (allocations, imports, mappings, frees, submissions, its last fence), the ring timestamp, and
 * any GPU SMMU context fault (FSR, FAR, FSYNR0 of bank 0; cleared once logged); a line only when
 * something changed. Which process renders through the GPU, and whether the GPU faults on it.
 */
static void
gpu_watch(void)
{
	char last[GPU_MAX_CLIENTS][160] = {};
	uint32_t last_ring = ~0u, last_fsr = 0, dumped = ~0u, last_issued = 0;
	for (unsigned t = 0; ; t++) {   /* 0193: as long as the system runs (lines only on change) */
		gpu_sleep(5000);
		lck_mtx_lock(&gpu_lock);
		gpu_bo_reap();   /* wuji: buffers of closed clients whose work has retired since */
		/* 0219: how much of each window is mapped, and of the pool taken (allocations; imports are the caller's pages). */
		uint64_t mapped[GPU_MAX_CLIENTS] = {}, pooled = 0;
		for (unsigned j = 0; j < GPU_MAX_BOS; j++) {
			const struct gpu_bo *b = &gpu_bos[j];
			if (b->used && b->client >= 0 && b->client < (int)GPU_MAX_CLIENTS) {
				mapped[b->client] += b->iova ? b->bytes : 0;
				pooled += b->pages ? 0 : b->bytes;
			}
		}
		for (unsigned i = 0; i < GPU_MAX_CLIENTS; i++) {
			char now[160];
			if (!gpu_clients[i].used) {
				snprintf(now, sizeof(now), "-");
			} else {
				snprintf(now, sizeof(now), "%s alloc %u import %u map %u free %u submit %u fence %u; "
				    "mapped %llu of %llu MiB, pool %llu of %llu MiB",
				    gpu_clients[i].name, gpu_clients[i].allocs, gpu_clients[i].imports, gpu_clients[i].maps,
				    gpu_clients[i].frees, gpu_clients[i].submits, gpu_clients[i].fence, mapped[i] >> 20,
				    gpu_clients[i].va_size >> 20, pooled >> 20, gpu_pool_bytes >> 20);
			}
			if (strcmp(now, last[i]) != 0) {
				printf("[PUGPU] WATCH: %u s client %u: %s\n", (t + 1) * 5, i, now);
				strlcpy(last[i], now, sizeof(last[i]));
			}
		}
		const volatile uint32_t *mem = (const volatile uint32_t *)(gpu_bufs[2].va + MEMPTRS_OFF);
		flush_dcache64((addr64_t)gpu_bufs[2].pa + MEMPTRS_OFF, 16, TRUE);
		uint32_t ring = mem[1], fsr = gpu_rd(gpu_smmu_va, gpu_smmu.cb + 0x58);
		if ((ring != last_ring || fsr != last_fsr) && gpu_gx_get()) {
			printf("[PUGPU] WATCH: %u s ring timestamp %u (issued %u) rbbm %08x cp int %08x rptr %u wptr %u; "
			    "table pages %u of %u\n", (t + 1) * 5, ring, gpu_seqno, gr(RBBM_STATUS_A8XX),
			    gr(CP_INTERRUPT_STATUS_GLOBAL), gr(CP_RB_RPTR), ring_wptr, gpu_smmu.tnext, gpu_smmu.tpages);
			gpu_gx_put();
			last_ring = ring;
		} else if ((int32_t)(last_issued - ring) > 0 && ring != dumped) {
			/* 0196: work that was already pending at the last tick, no progress since (bb22's
			 * dump caught a submission issued just before an idle tick). */
			gpu_hang_dump(ring);   /* 5 s and more without progress, work pending */
			dumped = ring;
		}
		if (fsr && fsr != last_fsr) {
			printf("[PUGPU] WATCH: SMMU fault fsr %08x far %08x%08x fsynr0 %08x\n", fsr,
			    gpu_rd(gpu_smmu_va, gpu_smmu.cb + 0x64), gpu_rd(gpu_smmu_va, gpu_smmu.cb + 0x60),
			    gpu_rd(gpu_smmu_va, gpu_smmu.cb + 0x68));
			gpu_wr(gpu_smmu_va, gpu_smmu.cb + 0x58, fsr);
		}
		last_fsr = fsr;   /* bit 10 stays set from boot on (bb2 log); log changes only */
		last_issued = gpu_seqno;
		lck_mtx_unlock(&gpu_lock);
	}
}

/*
 * Patch 0198 (first version 0197): GPU frequency scaling. The busy counter of Linux a8xx_gpu_busy: the
 * GMU's CX power counter 0 counts XO (19.2 MHz) ticks while the GPU is busy (a8xx hw_init:
 * GPU_GMU_AO_GPU_CX_BUSY_MASK 0xff000000, POWER_COUNTER_SELECT_XOCLK_0 countable 5, POWER_COUNTER_ENABLE).
 * 0197's simple_ondemand at 90/5 every 50 ms swung 160 <-> 1200 MHz (bb25: up to 109 changes in 10 s; a
 * frame that keeps 160 MHz 95 % busy keeps 1200 MHz 13 % busy, and 13 % at 85 % asked for 180 MHz).
 * Now, after Linux msm_gpu_devfreq (upthreshold 50, downdifferential 10, boost on activity after
 * idle) and KGSL (10 ms windows, a 50 ms busy ceiling, 80 ms idle timeout, the phone DT's per-level
 * bus-freq of bin qcom,gpu-pwrlevels-1, initial level 222 MHz):
 *   - every 16 ms (one frame), the frequency that would have kept the window 50 % busy;
 *   - up at once to the lowest level at or above 1.1 x that; to the top after a window over 85 %
 *     busy or 50 ms busy without a break;
 *   - down one level only after 4 windows in a row (one more right after a step up) that would
 *     have needed at most 0.8 x the next lower level; windows without work do not count;
 *   - 80 ms without work: back to the initial level 222 MHz;
 *   - work after 50 ms or more without a submission (pandora_gpu_submit wakes this thread): a floor
 *     of max(2 x the current frequency, 578 MHz) for 50 ms (msm_devfreq_active's boost);
 *   - bandwidth: the level's DT bus-freq index, in the same HFI_H2F_MSG_GX_BW_PERF_VOTE.
 * Off with pandora_gpu_perf (a fixed level, 0196); pandora_gpu_perf_max caps it (default 18). A line
 * every 10 s: busy share, the levels used, changes, boosts.
 * Patch 0213: a temperature cap. bsd/dev/pandora_cpu.c reads the GPU's sensors and, as the phone's
 * DT asks for (gpuss-N tj_cfg 95 C, step_wise on the kgsl cooling device), lowers
 * pandora_gpu_thermal_top one level every 100 ms above 95 C and raises it below; the level asked
 * for, the boost floor included, never goes over it.
 */
uint32_t pandora_gpu_thermal_top;           /* 0213: highest level allowed, 0 = no temperature cap */
uint32_t pandora_gpu_body_top;              /* 0257: the same from the body temperature (pandora_therm.c) */
const uint32_t pandora_gpu_level_count = (WUJI_GPU_VARIANT & GPU_VAR_GX15) ? GPU_NKGSL : GPU_NLEGACY;   /* levels 1 .. this */
#define GMU_AO_GPU_CX_BUSY_MASK       0x23b0eu
#define GMU_POWER_COUNTER_ENABLE_A8   0x1fc10u
#define GMU_POWER_COUNTER_SELECT_XO0  0x1fc40u
#define GMU_POWER_COUNTER_SELECT_XO1  0x1fc41u   /* countable 4: IFPC entries (a8xx hw_init) */
#define GMU_POWER_COUNTER_XO1_L       0x1fca2u
#define GMU_POWER_COUNTER_XO0_L       0x1fca0u
#define GMU_POWER_COUNTER_XO0_H       0x1fca1u
#define DCVS_TICK_MS        16u
#define DCVS_INITIAL_HZ     222000000u  /* qcom,initial-pwrlevel 15 of 18 (descending) = 222 MHz */
#define DCVS_BOOST_MIN_HZ   578000000u
#define DCVS_BOOST_NS       (50ull * NSEC_PER_MSEC)
#define DCVS_IDLE_NS        (80ull * NSEC_PER_MSEC)
#define DCVS_CEILING_NS     (50ull * NSEC_PER_MSEC)


/*
 * 0324: a context fault as it happens. The DCVS thread wakes every 16 ms; the watch looks every 5 s, when the job
 * that faulted has long retired (post18: two reads of address 0, then a hang, and no way to tell whose). Each new
 * fault: its address and syndromes, UCHE_CLIENT_PF (the part of the GPU behind a UCHE fault, as Linux's
 * a6xx_fault_handler reads it), and the job then on the GPU, the first one not retired. The watch still clears
 * the status. FSR bit 10 stays set from boot on (the watch's note), so only the other bits count.
 */
#define UCHE_CLIENT_PF_A8XX 0x0e11u
static uint32_t gpu_fault_fsr, gpu_fault_far;

static void
gpu_fault_check(void)
{
	const uint32_t fsr = gpu_rd(gpu_smmu_va, gpu_smmu.cb + 0x58);
	if ((fsr & ~0x400u) == 0) {
		gpu_fault_fsr = fsr;
		return;
	}
	const uint32_t far_lo = gpu_rd(gpu_smmu_va, gpu_smmu.cb + 0x60);
	if (fsr == gpu_fault_fsr && far_lo == gpu_fault_far) {
		return;
	}
	gpu_fault_fsr = fsr;
	gpu_fault_far = far_lo;
	const volatile uint32_t *mem = (const volatile uint32_t *)(gpu_bufs[2].va + MEMPTRS_OFF);
	flush_dcache64((addr64_t)gpu_bufs[2].pa + MEMPTRS_OFF, 16, TRUE);
	const uint32_t ring = mem[1];
	const struct gpu_hist *h = &gpu_hist[(ring + 1) % GPU_HIST];
	const bool known = h->seq == ring + 1 && h->client >= 0 && h->client < (int)GPU_MAX_CLIENTS;
	const bool gx = gpu_gx_get();
	const uint32_t client_pf = gx ? gr(UCHE_CLIENT_PF_A8XX) : 0;
	if (gx) gpu_gx_put();
	printf("[PUGPU] FAULT: fsr %08x far %08x%08x fsynr0 %08x fsynr1 %08x uche client pf %08x; retired %u issued %u; "
	    "next fence %u client %d (%s) thread %u ibs %u ib0 %llx+%u\n", fsr,
	    gpu_rd(gpu_smmu_va, gpu_smmu.cb + 0x64), far_lo, gpu_rd(gpu_smmu_va, gpu_smmu.cb + 0x68),
	    gpu_rd(gpu_smmu_va, gpu_smmu.cb + 0x6c), client_pf, ring, gpu_seqno, h->seq, h->client,
	    known ? gpu_clients[h->client].name : "?", h->thread, h->n, (unsigned long long)h->ib0, h->dw0);
}

static uint64_t
gpu_busy_ticks(void)
{
	uint32_t hi = gmu_rd(GMU_POWER_COUNTER_XO0_H), lo = gmu_rd(GMU_POWER_COUNTER_XO0_L);
	uint32_t hi2 = gmu_rd(GMU_POWER_COUNTER_XO0_H);
	if (hi2 != hi) {
		lo = gmu_rd(GMU_POWER_COUNTER_XO0_L);
	}
	return ((uint64_t)hi2 << 32) | lo;
}

/* The last fence the ring retired (memptrs, as gpu_watch reads it). */
static uint32_t
gpu_retired(void)
{
	const volatile uint32_t *mem = (const volatile uint32_t *)(gpu_bufs[2].va + MEMPTRS_OFF);
	flush_dcache64((addr64_t)gpu_bufs[2].pa + MEMPTRS_OFF, 16, TRUE);
	return mem[1];
}

/* One GX_BW_PERF_VOTE; 0xff in a field: unchanged (KGSL INVALID_DCVS_IDX). */
static bool
gpu_vote_raw(uint32_t freq, uint32_t bw)
{
	static uint32_t vote[4];
	vote[1] = 1;            /* ack_type: blocking */
	vote[2] = freq;
	vote[3] = bw | gpu_ab_none();
	return hfi_send(HFI_H2F_MSG_GX_BW_PERF_VOTE, vote, 4);
}

/*
 * KGSL kgsl_pwrctrl_pwrlevel_change: raising, the bus vote (gen8_hwsched_bus_set) goes before the clock (gen8_hwsched_clock_set);
 * lowering, the clock goes first. Each is its own message with the other field 0xff, and an unchanged bus level is not sent.
 * wuji-gpu-split=0: the old combined vote.
 */
static bool
gpu_vote(uint32_t perf)
{
	static int32_t split = -1;
	if (split < 0) {
		uint32_t v = 1;
		(void)PE_parse_boot_argn("wuji-gpu-split", &v, sizeof(v));
		split = v != 0;
	}
	const uint32_t bw = wuji_gpu_bandwidth(perf, gpu_opps[perf - 1].bw);   /* the level's qcom,bus-freq */
	if (!split || !gpu_vote_at) {
		const bool ok = gpu_vote_raw(perf, bw);
		if (ok) {
			gpu_vote_at = perf;
			gpu_vote_bw_at = bw;
			gpu_gmu_clock(gpu_ddr_kbps[bw]);
		}
		return ok;
	}
	const bool up = perf > gpu_vote_at;
	if (up && bw != gpu_vote_bw_at) {
		if (!gpu_vote_raw(0xffu, bw)) return false;
		gpu_vote_bw_at = bw;
	}
	if (perf != gpu_vote_at) {
		if (!gpu_vote_raw(perf, 0xffu)) return false;
		gpu_vote_at = perf;
	}
	if (!up && bw != gpu_vote_bw_at) {
		if (!gpu_vote_raw(0xffu, bw)) return false;
		gpu_vote_bw_at = bw;
	}
	gpu_gmu_clock(gpu_ddr_kbps[gpu_vote_bw_at]);
	return true;
}

/* The lowest level up to TOP whose frequency is at least HZ (TOP when none is). */
static uint32_t
gpu_level_for(uint64_t hz, uint32_t top)
{
	uint32_t l = 1;
	while (l < top && gpu_opps[l - 1].hz < hz) {
		l++;
	}
	return l;
}

/*
 * b10 (perf P11): the GPU's busy share at the fixed vote, without DCVS (pandora_gpu_perf set): the GMU's XO busy counter, set up with
 * the three writes gpu_dcvs_thread makes (CX busy mask, countable 5 on power counter 0, enable; Linux a8xx hw_init) and then only
 * read: no vote, no level, no corner change. Sampled every second; a row every 30 s: the share busy, the busiest second, the seconds
 * over 50 % and 90 %, and the submissions. Busy near 100 % in the UI stretch says the fixed 500 MHz is the limit; low busy with slow
 * frames points at the CPU (SUBMIT) or DDR (P8) instead.
 */
static void
gpu_busy_thread(void *arg, wait_result_t result)
{
	(void)arg;
	(void)result;
	gmu_wr(GMU_AO_GPU_CX_BUSY_MASK, 0xff000000u);
	gmu_wr(GMU_POWER_COUNTER_SELECT_XO0, (gmu_rd(GMU_POWER_COUNTER_SELECT_XO0) & ~0xffu) | (1u << 5));
	gmu_wr(GMU_POWER_COUNTER_ENABLE_A8, 1);
	GPU_LOG("[PUGPU] BUSY: counting at the fixed %u MHz, %u KBps (no DCVS), a row every 30 s\n",
	    gpu_opps[gpu_fixed_perf ? gpu_fixed_perf - 1 : 0].hz / 1000000, gpu_ddr_kbps[gpu_fixed_bw]);
	uint64_t last_busy = gpu_busy_ticks(), last_t = mach_absolute_time(), win_busy = 0, win_ns = 0, peak = 0;
	uint32_t last_seq = gpu_seqno, over50 = 0, over90 = 0;
	for (unsigned s = 1; ; s++) {
		gpu_sleep(1000);
		const uint64_t busy = gpu_busy_ticks(), t = mach_absolute_time();
		uint64_t ns = 0;
		absolutetime_to_nanoseconds(t - last_t, &ns);
		const uint64_t busy_ns = MIN(ns, (busy - last_busy) * 625 / 12);   /* 52.083 ns per XO tick */
		last_busy = busy;
		last_t = t;
		win_busy += busy_ns;
		win_ns += ns;
		const uint64_t permille = ns ? busy_ns * 1000 / ns : 0;
		peak = MAX(peak, permille);
		over50 += permille >= 500;
		over90 += permille >= 900;
		if (s % 30 == 0 && win_ns) {
			const uint32_t seq = gpu_seqno;
			GPU_LOG("[PUGPU] BUSY: %u s: busy %llu.%llu%% (%llu ms), busiest second %llu%%, seconds over 50%% %u, over 90%% %u, "
			    "%u submissions\n", s, win_busy * 100 / win_ns, win_busy * 1000 / win_ns % 10, win_busy / 1000000, peak / 10, over50,
			    over90, seq - last_seq);
			last_seq = seq;
			win_busy = win_ns = peak = 0;
			over50 = over90 = 0;
		}
	}
}

static void
gpu_dcvs_thread(void *arg, wait_result_t result)
{
	(void)arg;
	(void)result;
	uint32_t top = NGPU - 1, cur = 1;
	if (PE_parse_boot_argn("pandora_gpu_perf_max", &top, sizeof(top))) top = gpu_perf_from_legacy(top);
	top = MAX(1u, MIN(top, (uint32_t)NGPU - 1));
	gmu_wr(GMU_AO_GPU_CX_BUSY_MASK, 0xff000000u);
	gmu_wr(GMU_POWER_COUNTER_SELECT_XO0, (gmu_rd(GMU_POWER_COUNTER_SELECT_XO0) & ~0xffu) | (1u << 5));
	gmu_wr(GMU_POWER_COUNTER_ENABLE_A8, 1);
	/* wuji: wuji-gpu-perf-min=N, DCVS never goes below level N. Switching across the NOM boundary (level 9 <-> 10+) reset
	 * the tablet (apfs-71..84) while a fixed 578 MHz (apfs-85) and DCVS up to 500 MHz (apfs-75/76/81) ran; with N = 10
	 * DCVS stays within 578..1200 MHz. */
	uint32_t lmin = 1;
	if (PE_parse_boot_argn("wuji-gpu-perf-min", &lmin, sizeof(lmin))) lmin = gpu_perf_from_legacy(lmin);
	lmin = MAX(1u, MIN(lmin, top));
	const uint32_t initial = MAX(gpu_level_for(DCVS_INITIAL_HZ, top), lmin);
	const uint32_t nom = gpu_level_for(578000000u, NGPU - 1);   /* gpu-hyper: 10 in the legacy table, 7 in the kgsl one */
	if (gpu_vote(initial)) {
		cur = initial;
	}
	printf("[PUGPU] DCVS: on, levels 1..%u (%u..%u MHz), every %u ms, from %u MHz\n", top,
	    gpu_opps[0].hz / 1000000, gpu_opps[top - 1].hz / 1000000, DCVS_TICK_MS, gpu_opps[cur - 1].hz / 1000000);
	uint64_t last_busy = gpu_busy_ticks(), last_t = mach_absolute_time(), idle_since = last_t;
	uint64_t run_ns = 0, boost_until = 0, boost_hz = 0;
	uint64_t win_busy = 0, win_ns = 0, at_level[NGPU_MAX] = {};
	uint32_t down = 0, hold = 0, changes = 0, failed = 0, boosts = 0, dcvs_logs = 0, step = 0, nom_logs = 0, gmu_ticks = 0;
	(void)PE_parse_boot_argn("wuji-gpu-dcvs-step", &step, sizeof(step));
	/* wuji: idle at the initial level: a look a second (the fault check), until pandora_gpu_submit's kick wakes us. */
	bool doze = false;
	for (;;) {
		uint64_t deadline;
		clock_interval_to_deadline(doze ? 1000u : DCVS_TICK_MS, NSEC_PER_MSEC, &deadline);
		(void)assert_wait_deadline(&gpu_dcvs_chan, THREAD_UNINT, deadline);
		thread_block(THREAD_CONTINUE_NULL);
		gpu_fault_check();   /* 0324 */
		const uint64_t busy = gpu_busy_ticks(), t = mach_absolute_time();
		/* wuji: every 2 s, the GMU's side: AO host interrupts, GMU2HOST info, the response and debug queues'
		 * read/write indices (nobody drains the debug queue), the CM3 init result; to see what builds up after DCVS
		 * has been at NOM (apfs-82: the reset came 26 s after the last NOM level). */
		if (++gmu_ticks % 125u == 0) {
			uint32_t *rq = hfi_q(1), *dq = hfi_q(2);
			hfi_inval(rq, 48);
			hfi_inval(dq, 48);
			printf("[PUGPU] GMU: ao_irq %08x g2h %08x resp r/w %u/%u dbg r/w %u/%u init %08x lvl %u\n",
			    gmu_rd(GMU_AO_HOST_INTR_STATUS), gmu_rd(GMU_GMU2HOST_INTR_INFO), rq[10], rq[11], dq[10], dq[11],
			    gmu_rd(GMU_CM3_FW_INIT_RESULT), cur);
		}
		uint64_t ns, since;
		absolutetime_to_nanoseconds(t - last_t, &ns);
		const uint64_t busy_ns = MIN(ns, (busy - last_busy) * 625 / 12);   /* 52.083 ns per XO tick */
		last_busy = busy;
		last_t = t;
		if (!ns) {
			continue;
		}
		win_busy += busy_ns;
		win_ns += ns;
		at_level[cur] += ns;
		const bool pending = (int32_t)(gpu_seqno - gpu_retired()) > 0;
		const bool active = busy_ns > 0 || pending;
		/* Work after a gap without submissions: pandora_gpu_submit set the kick and woke us. */
		/* wuji: no idle boost once the floor is at or above the boost frequency (perf-min 10 = 578 MHz: doubling sent every
		 * frame after a gap to 1200 MHz, 87 % of the time at 1 % busy in apfs-86). */
		if (__atomic_exchange_n(&gpu_dcvs_kick, 0, __ATOMIC_RELAXED) && gpu_opps[lmin - 1].hz < DCVS_BOOST_MIN_HZ) {
			boost_hz = MAX(2ull * gpu_opps[cur - 1].hz, (uint64_t)DCVS_BOOST_MIN_HZ);
			absolutetime_to_nanoseconds(t, &since);
			boost_until = since + DCVS_BOOST_NS;
			boosts++;
		}
		absolutetime_to_nanoseconds(t, &since);
		const uint32_t floor = since < boost_until ? gpu_level_for(boost_hz, top) : 1;
		/* The frequency that would have kept this window 50 % busy. */
		const uint64_t need = (uint64_t)busy_ns * gpu_opps[cur - 1].hz * 2 / ns;
		run_ns = busy_ns * 100 >= ns * 95 ? run_ns + ns : 0;
		uint32_t want = cur;
		if (busy_ns * 100 > ns * 85 || run_ns >= DCVS_CEILING_NS) {
			want = top;
		} else if (gpu_level_for(need * 11 / 10, top) > cur) {
			want = gpu_level_for(need * 11 / 10, top);
		} else if (active) {
			if (cur > lmin && need * 10 <= (uint64_t)gpu_opps[cur - 2].hz * 8) {
				if (++down >= 4 + hold) {
					want = cur - 1;
				}
			} else {
				down = 0;
			}
		} else {
			uint64_t idle;
			absolutetime_to_nanoseconds(t - idle_since, &idle);
			if (idle >= DCVS_IDLE_NS && cur != initial) {
				want = initial;
			}
		}
		if (active) {
			idle_since = t;
		}
		want = MAX(MAX(want, floor), lmin);
		const uint32_t tcap = __atomic_load_n(&pandora_gpu_thermal_top, __ATOMIC_RELAXED);
		if (tcap != 0 && want > tcap) {
			want = tcap;    /* 0213: temperature cap, over every other reason */
		}
		const uint32_t bcap = __atomic_load_n(&pandora_gpu_body_top, __ATOMIC_RELAXED);
		if (bcap != 0 && want > bcap) {
			want = bcap;    /* 0257: the body temperature's cap, likewise */
		}
		if (want != cur) {
			/* wuji: wuji-gpu-dcvs-step=N moves at most N levels a tick (0: any jump, as upstream). */
			if (step && want > cur + step) want = cur + step;
			if (step && cur > want + step) want = cur - step;
			/* wuji: every crossing of the NOM boundary (level 10, 578 MHz), to see the last one before a reset. */
			if ((want >= nom) != (cur >= nom) && nom_logs < 4000) {
				nom_logs++;
				printf("[PUGPU] DCVS %u -> %u MHz (busy %llu%%, floor %u)\n", gpu_opps[cur - 1].hz / 1000000,
				    gpu_opps[want - 1].hz / 1000000, (unsigned long long)(busy_ns * 100 / ns), floor);
			}
			if (gpu_vote(want)) {
				hold = want > cur ? 1 : 0;
				cur = want;
				changes++;
			} else {
				failed++;
			}
			down = 0;
		}
		{
			uint64_t idle_ns;
			absolutetime_to_nanoseconds(t - idle_since, &idle_ns);
			doze = !active && cur == initial && since >= boost_until && idle_ns >= DCVS_IDLE_NS;
		}
		if (win_ns >= 10ull * NSEC_PER_SEC) {
			char used[200];
			int n = 0;
			used[0] = 0;
			for (uint32_t l = 1; l < NGPU && n >= 0 && n < (int)sizeof(used); l++) {
				if (at_level[l] * 100 / win_ns >= 1) {
					n += snprintf(used + n, sizeof(used) - n, " %u:%llu%%", gpu_opps[l - 1].hz / 1000000,
					    at_level[l] * 100 / win_ns);
				}
				at_level[l] = 0;
			}
			if (dcvs_logs < 3u || changes || boosts || failed || win_busy > 0) {
				dcvs_logs++;
				printf("[PUGPU] DCVS: busy %llu%%, MHz:time%s, %u changes, %u boosts, %u failed, now %u MHz\n",
				    win_busy * 100 / win_ns, used, changes, boosts, failed, gpu_opps[cur - 1].hz / 1000000);
			}
			win_busy = win_ns = 0;
			changes = failed = boosts = 0;
		}
	}
}

/*
 * ---- gpu-hyper: the governor and the step test (wuji-f WUJI_F_GPU_GOV, kgsl table only) -------------------------------------
 *
 * The governor is adapted from UniXNU ios-hyper drivers/board/adreno_gen8.c gov_thread / gov_to / gov_wake_index
 * (SPDX-License-Identifier: APSL-2.0; ios-hyper's file is itself from dada's Adreno 830 driver, superboyyy/hakios-arm64e-dada,
 * APSL 2.0; Portions Copyright (c) the ios-hyper and HakiOS authors, under the Apple Public Source License 2.0,
 * https://opensource.apple.com/apsl/). Its rules, unchanged: a look every 16 ms; the lowest level that would have done the look's
 * work in 50 % of the time, up at once, the ceiling at once from 85 % busy, down after 200 ms to the most any look wanted; the
 * frame rule (the level at which the longest submission since the last look would have taken 4 ms); at least 422 MHz while
 * anything is drawn; nothing submitted and all done for 300 ms: rest at 222 MHz and sleep until the next submission, which wakes
 * at about 900 MHz (902); work in hand with nothing retired for 5 s: the resting level; a vote the GMU does not ack ends the
 * governor and the level stays. wuji's changes: the busy share comes from the GMU's XO busy counter (as the DCVS thread), the
 * frame time from the fence interrupt (gpu_frame_note), the ceiling is wg-max (up to 1300 MHz) under wuji_cpu's GPU thermal
 * and body caps, the bandwidth of each level is its DT bus-freq (as ios-hyper), and each crossing of 500 <-> 578 MHz is logged.
 */
#define GOV_LOOK_MS        16u
#define GOV_IDLE_LOOKS     ((300u + GOV_LOOK_MS - 1) / GOV_LOOK_MS)
#define GOV_DOWN_LOOKS     ((200u + GOV_LOOK_MS - 1) / GOV_LOOK_MS)
#define GOV_STUCK_LOOKS    (5000u / GOV_LOOK_MS)
#define GOV_LOAD           50u
#define GOV_JUMP           85u
#define GOV_FRAME_US       4000u
#define GOV_REST_HZ        222000000u
#define GOV_LEAST_HZ       422000000u
#define GOV_WAKE_HZ        902000000u
#define GOV_SAY_MS         30000u
#define GOV_CROSS_HZ       578000000u
#define GOV_CROSS_LOGS     200u

/* The GMU's side in one line, for the last line before a reset. */
static void
gpu_gmu_health(const char *who, uint32_t level)
{
	uint32_t *rq = hfi_q(1), *dq = hfi_q(2);
	hfi_inval(rq, 48);
	hfi_inval(dq, 48);
	GPU_LOG("[PUGPU] %s: at %u MHz; GMU ao_irq %08x g2h %08x resp r/w %u/%u dbg r/w %u/%u init %08x pwr_clk %08x rpmh %08x "
	    "gmu %u MHz (%u moves) ifpc %u fenced irqs %u\n", who,
	    gpu_opps[level - 1].hz / 1000000, gmu_rd(GMU_AO_HOST_INTR_STATUS), gmu_rd(GMU_GMU2HOST_INTR_INFO), rq[10], rq[11], dq[10],
	    dq[11], gmu_rd(GMU_CM3_FW_INIT_RESULT), gmu_rd(GMU_PWR_CLK_STATUS), gmu_rd(0x1f7e9),
	    gmu_clk_mhz, gmu_clk_moves, gmu_rd(GMU_POWER_COUNTER_XO1_L), gpu_irq_fenced);
}

/* GX_BW_PERF_VOTE for LEVEL with bandwidth index BW. */
static bool
gpu_vote_bw(uint32_t level, uint32_t bw)
{
	static uint32_t vote[4];
	vote[1] = 1;            /* ack_type: blocking */
	vote[2] = level;
	vote[3] = wuji_gpu_bandwidth(level, bw) | gpu_ab_none();
	const bool ok = hfi_send(HFI_H2F_MSG_GX_BW_PERF_VOTE, vote, 4);
	if (ok) {
		gpu_vote_at = level;
		gpu_vote_bw_at = vote[3] & 0xffffu;
	}
	return ok;
}

static uint32_t gov_crossings;
static uint32_t gov_trace, gov_id, gov_follow; /* governor thread only */

/* A thermal limit has priority over both the drawing floor and idle target. */
static uint32_t
gpu_gov_cap(uint32_t target)
{
	const uint32_t thermal = __atomic_load_n(&pandora_gpu_thermal_top, __ATOMIC_RELAXED);
	const uint32_t body = __atomic_load_n(&pandora_gpu_body_top, __ATOMIC_RELAXED);
	if (thermal && target > thermal) target = thermal;
	if (body && target > body) target = body;
	return target;
}

/* ios-hyper gov_to: vote INDEX (its bus-freq with it) unless already there. */
static bool
gov_to(uint32_t *at, uint32_t index, uint32_t *votes)
{
	if (index == *at) {
		return true;
	}
	const bool cross = (gpu_opps[index - 1].hz >= GOV_CROSS_HZ) != (gpu_opps[*at - 1].hz >= GOV_CROSS_HZ);
	if (cross && gov_crossings < GOV_CROSS_LOGS) {
		GPU_LOG("[PUGPU] gov: %u -> %u MHz (crossing %u)\n", gpu_opps[*at - 1].hz / 1000000, gpu_opps[index - 1].hz / 1000000,
		    gov_crossings + 1);
	}
	const bool trace = gov_trace == 1 && gov_id < 128;
	if (trace) {
		gov_id++;
		GPU_LOG("[PUGPU] GVT %u ask %u->%u MHz ddr %u->%u seq %u\n", gov_id,
		    gpu_opps[*at - 1].hz / 1000000, gpu_opps[index - 1].hz / 1000000,
		    (unsigned)gpu_opps[*at - 1].bw, (unsigned)gpu_opps[index - 1].bw, (hfi_seq + 1u) % 0xfffu);
	}
	const bool accepted = gpu_vote(index);
	if (trace) {
		GPU_LOG("[PUGPU] GVT %u return %u seq %u submitted %u\n", gov_id, (unsigned)accepted,
		    hfi_seq % 0xfffu, __atomic_load_n(&gpu_seqno, __ATOMIC_RELAXED));
		gov_follow = accepted ? gov_id : 0;
	}
	if (!accepted) {
		return false;
	}
	gov_crossings += cross;
	*at = index;
	(*votes)++;
	return true;
}

static void
gpu_gov_thread(void *arg, wait_result_t result)
{
	(void)arg;
	(void)result;
	gmu_wr(GMU_AO_GPU_CX_BUSY_MASK, 0xff000000u);
	gmu_wr(GMU_POWER_COUNTER_SELECT_XO0, (gmu_rd(GMU_POWER_COUNTER_SELECT_XO0) & ~0xffu) | (1u << 5));
	gmu_wr(GMU_POWER_COUNTER_SELECT_XO1, (gmu_rd(GMU_POWER_COUNTER_SELECT_XO1) & ~0xffu) | 4u);
	gmu_wr(GMU_POWER_COUNTER_ENABLE_A8, 1);
	const uint32_t top = wuji_gov_top, rest = gpu_level_for(GOV_REST_HZ, top);
	const uint32_t least = gpu_level_for(GOV_LEAST_HZ, top), wake = gpu_level_for(GOV_WAKE_HZ, top);
	uint32_t at = gpu_fixed_perf ? gpu_fixed_perf : 1, votes = 0, quiet = 0, down = 0, down_most = 0, stuck = 0, frames = 0;
	uint32_t submitted = gpu_seqno, done = gpu_retired(), says = 0;
	(void)PE_parse_boot_argn("wg-log", &gov_trace, sizeof(gov_trace));
	uint64_t ms_at[NGPU_MAX] = {}, worked_ns = 0;
	uint64_t last_busy = gpu_busy_ticks(), then = mach_absolute_time(), said = then;
	__atomic_store_n(&gpu_frame_longest_abs, 0, __ATOMIC_RELAXED);
	__atomic_store_n(&gpu_gov_frames, true, __ATOMIC_RELEASE);
	GPU_LOG("[PUGPU] gov: on (gpu-hyper, ios-hyper rules): rest %u MHz, at least %u while drawing, wake %u, to %u; look %u ms, "
	    "frame %u us; from %u MHz\n", gpu_opps[rest - 1].hz / 1000000, gpu_opps[least - 1].hz / 1000000, gpu_opps[wake - 1].hz / 1000000,
	    gpu_opps[top - 1].hz / 1000000, GOV_LOOK_MS, GOV_FRAME_US, gpu_opps[at - 1].hz / 1000000);
	for (;;) {
		bool rested = false;
		uint64_t deadline;
		if (quiet >= GOV_IDLE_LOOKS) {
			if (!gov_to(&at, MIN(rest, gpu_gov_cap(top)), &votes)) {
				break;
			}
			clock_interval_to_deadline(GOV_SAY_MS, NSEC_PER_MSEC, &deadline);
			(void)assert_wait_deadline(&gpu_dcvs_chan, THREAD_UNINT, deadline);
			if (__atomic_load_n(&gpu_seqno, __ATOMIC_RELAXED) != submitted) {
				clear_wait(current_thread(), THREAD_AWAKENED);
			}
			thread_block(THREAD_CONTINUE_NULL);
			(void)__atomic_exchange_n(&gpu_dcvs_kick, 0, __ATOMIC_RELAXED);
			rested = true;
		} else {
			clock_interval_to_deadline(GOV_LOOK_MS, NSEC_PER_MSEC, &deadline);
			(void)assert_wait_deadline(&gpu_dcvs_chan, THREAD_UNINT, deadline);
			thread_block(THREAD_CONTINUE_NULL);
		}
		gpu_fault_check();   /* 0324 */
		const uint64_t now = mach_absolute_time(), busy = gpu_busy_ticks();
		uint64_t ns = 0, longest_ns = 0;
		absolutetime_to_nanoseconds(now - then, &ns);
		then = now;
		const uint64_t took_ns = MIN(ns, (busy - last_busy) * 625 / 12);   /* 52.083 ns per XO tick */
		last_busy = busy;
		ms_at[at] += ns / NSEC_PER_MSEC;
		worked_ns += took_ns;
		absolutetime_to_nanoseconds(__atomic_exchange_n(&gpu_frame_longest_abs, 0, __ATOMIC_RELAXED), &longest_ns);
		const uint32_t submitted_now = __atomic_load_n(&gpu_seqno, __ATOMIC_RELAXED), done_now = gpu_retired();
		const bool all_done = (int32_t)(submitted_now - done_now) <= 0;
		const uint32_t cap = gpu_gov_cap(top);
		if (gov_follow) {
			GPU_LOG("[PUGPU] GVT %u sample submitted %u done %u busy_us %llu slept %u\n",
			    gov_follow, submitted_now, done_now, took_ns / 1000ull, (unsigned)rested);
			gov_follow = 0;
		}
		if (done_now != done || took_ns != 0 || all_done) {
			done = done_now;
			stuck = 0;
		} else if (++stuck == GOV_STUCK_LOOKS) {
			GPU_LOG("[PUGPU] gov: work in hand for %u s and none of it done: the resting level until it is\n",
			    GOV_STUCK_LOOKS * GOV_LOOK_MS / 1000);
		}
		bool ok = true;
		if (stuck >= GOV_STUCK_LOOKS) {
			quiet = down = down_most = 0;
			ok = gov_to(&at, MIN(cap, rest), &votes);
		} else if (submitted_now == submitted && took_ns == 0) {
			/* nothing new; what was given may still be at work: a long submission counts only once it is over */
			if (all_done) {
				quiet++;
				if (at > cap) ok = gov_to(&at, cap, &votes);
			} else {
				quiet = 0;
				ok = gov_to(&at, cap, &votes);
			}
		} else if (rested || quiet >= GOV_IDLE_LOOKS) {
			quiet = down = down_most = 0;
			ok = gov_to(&at, MIN(cap, wake), &votes);
		} else {
			quiet = 0;
			const uint64_t load = ns ? MIN(100ull, took_ns * 100 / ns) : 0;
			const uint64_t mhz = gpu_opps[at - 1].hz / 1000000;
			uint64_t need = mhz * load / GOV_LOAD;
			if (longest_ns > GOV_FRAME_US * 1000ull) {
				const uint64_t frame_need = MIN(mhz * longest_ns / (GOV_FRAME_US * 1000ull), 100000ull);
				if (frame_need > need) {
					need = frame_need;
					frames++;
				}
			}
			uint32_t want = MIN(cap, least);
			while (want < cap && gpu_opps[want - 1].hz / 1000000 < need) {
				want++;
			}
			if (load >= GOV_JUMP) {
				want = cap;
			}
			if (want >= at || at > cap) {
				down = down_most = 0;
			} else {
				down_most = MAX(down_most, want);
				if (++down < GOV_DOWN_LOOKS) {
					want = at;
				} else {
					want = down_most;
					down = down_most = 0;
				}
			}
			ok = gov_to(&at, MIN(want, cap), &votes);
		}
		if (!ok) {
			break;
		}
		submitted = submitted_now;
		uint64_t since = 0;
		absolutetime_to_nanoseconds(now - said, &since);
		if (since >= GOV_SAY_MS * 1000000ull) {
			char line[200];
			int n = 0;
			line[0] = 0;
			for (uint32_t l = 1; l < NGPU && n >= 0 && n < (int)sizeof(line); l++) {
				if (ms_at[l]) {
					n += snprintf(line + n, sizeof(line) - n, " %u:%llu", gpu_opps[l - 1].hz / 1000000, ms_at[l]);
				}
				ms_at[l] = 0;
			}
			GPU_LOG("[PUGPU] gov: %llu s, worked %llu ms, %u votes, %u crossings in all, %u looks raised for a frame, caps %u/%u; "
			    "MHz:ms%s\n", since / NSEC_PER_SEC, worked_ns / 1000000, votes, gov_crossings, frames, __atomic_load_n(&pandora_gpu_thermal_top, __ATOMIC_RELAXED), __atomic_load_n(&pandora_gpu_body_top, __ATOMIC_RELAXED), line);
			if (++says % 2 == 0) gpu_gmu_health("gov", at);
			worked_ns = 0;
			votes = frames = 0;
			said = now;
		}
	}
	__atomic_store_n(&gpu_gov_frames, false, __ATOMIC_RELEASE);
	GPU_LOG("[PUGPU] gov: the GMU did not take a level: the governor ends (last %u MHz)\n", gpu_opps[at - 1].hz / 1000000);
	gpu_gmu_health("gov end", at);
}

/*
 * gpu-hyper step test (wuji-f WUJI_F_GPU_GOV with pandora_gpu_perf): from the fixed level (500 MHz), at fixed uptimes, one
 * logged vote at a time, each line written before the vote and the GMU's state after it, a heartbeat every 10 s, so the last
 * line on disk names the step a reset follows. At 90 s raise DDR to cover 726 MHz before changing GX.
 * Hold that vote through phases A and B. Phase A moves only GX: 578 at 120 s,
 * 646 at 180 s, 726 at 240 s, back at 300 s. Phase B: 500 <-> 578 MHz every second from 330 to 390 s (GX only). Phase C:
 * 500 <-> 646 MHz every second from 420 to 480 s with each level's DT bus-freq (GX and DDR). Then the fixed level for good.
 * A GPU thermal or body cap under a step's level holds the step back. A vote not acked ends the test.
 */
#define STEP_HEARTBEAT_S 10u
static const struct { uint16_t from_s, to_s; uint32_t a_hz, b_hz; uint8_t ddr; } gpu_steps[]
__attribute__((section("__DATA_CONST,__const"))) = {
	{ 120, 180, 578000000u, 0, 0 }, { 180, 240, 646000000u, 0, 0 }, { 240, 300, 726000000u, 0, 0 },
	{ 300, 330, 0, 0, 0 }, { 330, 390, 500000000u, 578000000u, 0 }, { 390, 420, 0, 0, 0 },
	{ 420, 480, 500000000u, 646000000u, 1 }, { 480, 0xffff, 0, 0, 0 },
};

static void
gpu_step_thread(void *arg, wait_result_t result)
{
	(void)arg;
	(void)result;
	gmu_wr(GMU_AO_GPU_CX_BUSY_MASK, 0xff000000u);
	gmu_wr(GMU_POWER_COUNTER_SELECT_XO0, (gmu_rd(GMU_POWER_COUNTER_SELECT_XO0) & ~0xffu) | (1u << 5));
	gmu_wr(GMU_POWER_COUNTER_ENABLE_A8, 1);
	const uint32_t base = gpu_fixed_perf ? gpu_fixed_perf : 1, base_bw = gpu_fixed_bw;
	uint32_t at = base, at_bw = base_bw, votes = 0;
	GPU_LOG("[PUGPU] STEP: test on (wuji-f 0x10 with pandora_gpu_perf): from %u MHz (bw %u); DDR at 90 s; A 578/646/726 at 120/180/240 s (GX "
	    "only), back at 300 s; B 500<->578 every 1 s 330-390 s; C 500<->646 with DDR 420-480 s; then %u MHz\n",
	    gpu_opps[base - 1].hz / 1000000, base_bw, gpu_opps[base - 1].hz / 1000000);
	uint64_t last_busy = gpu_busy_ticks(), last_t = mach_absolute_time(), beat_busy = 0, beat_ns = 0;
	uint32_t last_beat = 0, last_seq = gpu_seqno;
	for (;;) {
		gpu_sleep(1000);
		uint64_t up_ns = 0, ns = 0;
		const uint64_t t = mach_absolute_time(), busy = gpu_busy_ticks();
		absolutetime_to_nanoseconds(t, &up_ns);
		absolutetime_to_nanoseconds(t - last_t, &ns);
		beat_busy += MIN(ns, (busy - last_busy) * 625 / 12);
		beat_ns += ns;
		last_busy = busy;
		last_t = t;
		gpu_fault_check();
		const uint32_t up = (uint32_t)(up_ns / NSEC_PER_SEC);
		unsigned k = 0;
		while (k + 1 < sizeof(gpu_steps) / sizeof(gpu_steps[0]) && up >= gpu_steps[k].to_s) k++;
		uint32_t want = base, want_bw = base_bw;
		if (up >= gpu_steps[k].from_s && gpu_steps[k].a_hz) {
			const uint32_t hz = (gpu_steps[k].b_hz && (up & 1u)) ? gpu_steps[k].b_hz : gpu_steps[k].a_hz;
			want = gpu_level_for(hz, NGPU - 1);
		}
		const uint32_t tcap = __atomic_load_n(&pandora_gpu_thermal_top, __ATOMIC_RELAXED);
		const uint32_t bcap = __atomic_load_n(&pandora_gpu_body_top, __ATOMIC_RELAXED);
		if (tcap && want > tcap) want = tcap;
		if (bcap && want > bcap) want = bcap;
		if (up >= 90 && up < 390) {
			const uint32_t peak = gpu_level_for(726000000u, NGPU - 1);
			want_bw = MAX(base_bw, gpu_opps[peak - 1].bw_min);
		} else if (gpu_steps[k].ddr) {
			want_bw = gpu_opps[want - 1].bw;
		}
		want_bw = wuji_gpu_bandwidth(want, want_bw);
		if (want != at || want_bw != at_bw) {
			/* the line first: if the vote is what resets, it is the last one on disk */
			GPU_LOG("[PUGPU] STEP: %u s: %u -> %u MHz, bw %u -> %u (vote %u, caps %u/%u)\n", up, gpu_opps[at - 1].hz / 1000000,
			    gpu_opps[want - 1].hz / 1000000, at_bw, want_bw, votes + 1, tcap, bcap);
			if (!gpu_vote_bw(want, want_bw)) {
				GPU_LOG("[PUGPU] STEP: the GMU did not ack: the test ends at %u MHz\n", gpu_opps[at - 1].hz / 1000000);
				gpu_gmu_health("STEP end", at);
				break;
			}
			votes++;
			at = want;
			at_bw = want_bw;
			if (gpu_steps[k].b_hz == 0) gpu_gmu_health("STEP voted", at);   /* the toggles get the heartbeat only */
		}
		if (up >= last_beat + STEP_HEARTBEAT_S) {
			const uint32_t seq = gpu_seqno;
			GPU_LOG("[PUGPU] STEP: %u s: at %u MHz bw %u, busy %llu%%, %u submissions, %u votes\n", up, gpu_opps[at - 1].hz / 1000000,
			    at_bw, beat_ns ? beat_busy * 100 / beat_ns : 0, seq - last_seq, votes);
			gpu_gmu_health("STEP", at);
			last_beat = up;
			last_seq = seq;
			beat_busy = beat_ns = 0;
		}
	}
	/* the busy row instead, read-only */
	gpu_busy_thread(NULL, THREAD_AWAKENED);
}

static int
gpu_boot_level(void)
{
	int level = 0;   /* wuji: off unless asked for (pudding starts at 15) */
	if (!PE_parse_boot_argn("pudding_gpu", &level, sizeof(level))) {
		(void)PE_parse_boot_argn("pandora_gpu", &level, sizeof(level));
	}
	return level;
}

static void
gpu_thread(void *arg, wait_result_t result)
{
	int level = gpu_boot_level();
	(void)arg;
	(void)result;
	printf("[PUGPU]: Adreno 840v2 engine starting (target level=%d)\n", level);
	gpu_cmddb();
	if (gpu_read_cc(true)) {
		gpu_read_smmu();
		gpu_read_gmu();
		if (level >= 2) {
			bool on = gpu_level2();
			printf("[PUGPU]: level 2 %s\n", on ? "done" : "stopped");
			(void)gpu_read_cc(false);
			if (on) {
				gpu_read_smmu();
				gpu_read_gmu();
			}
			if (on && level >= 3) {
				bool ok = gpu_level3();
				printf("[PUGPU]: level 3 %s\n", ok ? "done" : "SCM call failed");
				(void)gpu_read_cc(false);
				gpu_read_gmu();
				if (ok && level >= 4) {
					bool ctx = gpu_level4a();
					printf("[PUGPU]: level 4a (GMU SMMU context) %s\n", ctx ? "done" : "stopped");
					gpu_read_gmu();
					if (ctx && level >= 5) {
						bool up = gpu_level5();
						printf("[PUGPU]: level 5 (GMU cold start) %s\n", up ? "done" : "stopped");
						if (up && level >= 6) {
							bool t = gpu_level6();
							printf("[PUGPU]: level 6 (HFI perf table) %s\n", t ? "done" : "stopped");
							if (t && level >= 7) {
								bool s = gpu_level7();
								printf("[PUGPU]: level 7 (HFI start) %s\n", s ? "done" : "stopped");
								if (s && level >= 8) {
									bool gx = gpu_level8();
									printf("[PUGPU]: level 8 (GX on) %s\n", gx ? "done" : "stopped");
									if (gx && level >= 9) {
										bool m = gpu_level9();
										printf("[PUGPU]: level 9 (GPU SMMU context, SQE) %s\n",
										    m ? "done" : "stopped");
										if (m && level >= 10) {
											bool cp = gpu_level10();
											printf("[PUGPU]: level 10 (CP) %s\n", cp ? "done" : "stopped");
											if (cp && level >= 11) {
												bool z = gpu_level11();
												bool can_cont = z || gpu_zap_missing;
												printf("[PUGPU]: level 11 (zap, non-secure) %s\n",
												    z ? "done" : (gpu_zap_missing ? "skipped (gen80200_zap.mbn not bundled yet; continuing secure-mode bring-up)" : "stopped"));
												if (can_cont && level >= 12) {
													bool i = gpu_level12();
													printf("[PUGPU]: level 12 (indirect buffer) %s\n",
													    i ? "done" : "stopped");
													if (i && level >= 13) {
														bool s = gpu_level13();
														printf("[PUGPU]: level 13 (pool, framed submit) %s\n",
														    s ? "done" : "stopped");
														if (s && level >= 14) {
															bool u = gpu_level14(level >= 15);
															printf("[PUGPU]: level 14 (user interface, zap=%d, hw_init=%d) %s\n",
															    gpu_zap_ok ? 1 : 0, level >= 15 ? 1 : 0, u ? "done" : "stopped");
															int metal = 0;
															(void)PE_parse_boot_argn("pandora_gpu_metal", &metal, sizeof(metal));
															uint32_t fixed = 0;
															const bool has_fixed = PE_parse_boot_argn("pandora_gpu_perf", &fixed, sizeof(fixed));
															if (u && !gpu_legacy && (gpu_wf & WUJI_F_GPU_GOV)) {
																/* gpu-hyper: the governor, or with a fixed level the step test */
																thread_t gov;
																if (kernel_thread_start(has_fixed ? gpu_step_thread : gpu_gov_thread, NULL, &gov) == KERN_SUCCESS) {
																	thread_deallocate(gov);
																}
															} else if (u && !has_fixed) {
																thread_t dcvs;   /* 0197 */
																if (kernel_thread_start(gpu_dcvs_thread, NULL, &dcvs) == KERN_SUCCESS) {
																	thread_deallocate(dcvs);
																}
															} else if (u) {
																thread_t busy;   /* b10 P11: read-only busy row */
																if (kernel_thread_start(gpu_busy_thread, NULL, &busy) == KERN_SUCCESS) {
																	thread_deallocate(busy);
																}
															}
															if (u && metal) {
																gpu_watch();
															}
														}
													}
												}
											}
										}
									}
								}
							}
						}
					}
				}
			}
		}
	}
	printf("[PUGPU]: done\n");
	(void)thread_terminate(current_thread());
	thread_block(THREAD_CONTINUE_NULL);
}

void
pandora_gpu_init(void)
{
	static bool started = false;
	if (started) {
		return;
	}
	started = true;
	thread_t thread;
	int level = gpu_boot_level();
	if (level <= 0) {
		printf("[PUGPU]: disabled by boot-arg (level=%d)\n", level);
		return;
	}
	(void)PE_parse_boot_argn("wuji-gpu-coherent", &gpu_coherent, sizeof(gpu_coherent));
	(void)PE_parse_boot_argn("wuji-gpu-import-rw-coherent", &gpu_import_rw_coherent, sizeof(gpu_import_rw_coherent));
	(void)PE_parse_boot_argn("wuji-gpu-hwcoh", &gpu_hw_coherent, sizeof(gpu_hw_coherent));
	printf("[PUGPU]: user buffers %s\n", !gpu_coherent ? "non-cacheable" : gpu_hw_coherent ?
	    "IO coherent (write-back inner shareable)" : "OwnedCoherent by maintenance (non-cacheable for the GPU, write-combined "
	    "CPU views, imports flushed at each submission)");
	/* wuji: the driver's large tables, kept out of __DATA (the 24A446 fileset layout has no room for them there). */
	const vm_size_t t_bos = sizeof(struct gpu_bo) * GPU_MAX_BOS, t_ext = sizeof(uint64_t) * GPU_POOL_EXTENTS,
	    t_hist = sizeof(struct gpu_hist) * GPU_HIST, t_freed = sizeof(struct gpu_freed) * GPU_FREED;
	vm_offset_t tables = 0;
	if (kmem_alloc(kernel_map, &tables, round_page(t_bos + 2 * t_ext + t_hist + t_freed + 64), KMA_ZERO | KMA_PERMANENT,
	    VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS || !tables) {
		printf("[PUGPU]: no memory for the driver tables\n");
		return;
	}
	gpu_bos = (struct gpu_bo *)tables;
	gpu_ext_off = (uint64_t *)(tables + t_bos);
	gpu_ext_len = (uint64_t *)(tables + t_bos + t_ext);
	gpu_hist = (struct gpu_hist *)(tables + ((t_bos + 2 * t_ext + 15) & ~(vm_size_t)15));
	gpu_freed = (struct gpu_freed *)(tables + ((t_bos + 2 * t_ext + t_hist + 31) & ~(vm_size_t)15));
	wuji_gpu_irq_init();   /* the GPU interrupt's attach, run by gpu_irq_start once level 14 is up (pandora_gpu_irq=0: polling) */
	/* Reserve contiguous GPU buffer pool before launchd starts and fragments physical memory. */
	if (level >= 13) {
		(void)gpu_pool_reserve();
	}
	if (kernel_thread_start(gpu_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
}

void
pudding_gpu_init(void)
{
	pandora_gpu_init();
}
