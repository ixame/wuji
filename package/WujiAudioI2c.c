/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * wuji audio (wuji-f 0x4): the amplifiers' I2C bus and the TLMM pins the audio path needs.
 *
 * Android's wuji.dts: qupv3_se4_i2c i2c@a90000 (QUPv3 wrapper 1 = qupv3_1 @ac0000, SE4), status "ok", dmas <&gpi_dma1 0 4 3 64 0>
 * (GPI channel pair 0, SE 4, protocol 3 = I2C), qcom,split-tx-dma-tre; pins qupv3_se4_i2c: GPIO 36 (SDA, qup1_se4_l0) and 37 (SCL,
 * qup1_se4_l1), 2 mA, pull-up. gpi_dma1: qcom,gpi-dma@a00000 + 0x60000, qcom,gpii-mask 0x1f, qcom,gpi-ee-offset 0x10000, iommus
 * <&apps_smmu 0xb6 0>. On it: aw882xx_smartpa@34 and @37 (WujiAudioAmp.c).
 *
 * Taken over:
 *   - UniXNU-pudding scripts/pudding_gpi.c + pudding_gpi.h (itself data-a-live wsl/pandora_gpi.c, verified on SM8850 QUP1 SE5
 *     0xa94000 reading the bq27z561 gauge, the same wrapper and GPI block as here): the register map, command/ring/TRE handling,
 *     pudding_gpi_open / _i2c / _close (pudding_gpi.c:30-402), renamed wa_gpi_*, its fbcon log replaced by WUJI_LOG.
 *   - pudding_battery.c:28-31 and pandora_amp.c:96-99 the wrapper 1 GCC vote register 0x52008 (wrapper core 18-19, m_axi 20, s_ahb 21;
 *     SE5 bit 27, so SE4 is bit 26 - as on SM8550, sheng TouchBoard.h; not seen on this SoC yet), pandora_amp.c:1506-1523 pg_vote's branch list
 *     (0x2315c, 0x23148, 0x23140, 0x23144) and the I2C clock {2, 5, 11, 22} pudding_battery.c:157 / pandora_amp.c:1458.
 *   - pandora_amp.c:136-148 pa_gpio (the TLMM control word), wuji's TouchProbe.cpp note that TLMM pins sit 0x1000 apart from
 *     0x0f100000 (0x0f0xxxxx hangs the bus), and TouchProbe.cpp seInit's SE interrupt clears before GSI mode.
 *   - Linux geni_se_select_gpi_mode (drivers/soc/qcom/qcom-geni-se.c) for an SE whose FIFO is not fused off.
 * SMMU: wuji's apfs-39 (TouchProbe.cpp smmuStreams) found stream 0xb6 already matched by the firmware to context bank 3 with stage-1
 * translation off and stage 2 bypassed, so this GPI reaches physical addresses one to one; nothing is written to the SMMU here.
 *
 * apfs-106 hang review (the order of every access to the wrapper, each announced by a "next:" line and a 1.2 s pause so the disk log
 * names it before a hang):
 *   1. TLMM GPIO 36/37 (always clocked; not in the DT's qcom,gpios-reserved list).
 *   2. GCC 0x52008: wrapper 1 core 2x / core / m_ahb / s_ahb (18-21, = DT qupv3_1 clocks m-ahb/s-ahb) and SE4 (26) voted.
 *   3. GCC branch status (CLK_OFF, bit 31) awaited, 10 ms each: the four wrapper branches pandora_amp.c pg_vote checks and - new -
 *      SE4's own branch, as pg_vote checks SE5's (0x18508) before it reads SE5. SE4's branch 0x183cc is now CONFIRMED: wuji's own
 *      UEFI clock table (uefi-wuji ClockDxe.efi, GCC offsets minus 0x10000 as WujiBt.cpp notes) has gcc_qupv3_wrap1_s4_clk CBCR
 *      0x83cc (its RCG 0x83dc) next to gcc_qupv3_wrap1_s5_clk 0x8508 (RCG 0x8518) and s3 0x8290: a 0x13c SE stride, as wrapper 3's
 *      RCGs. A branch that reads off stops the open (EIO, the value logged) - nothing of SE4 or the GPI is read (an unclocked QUP
 *      read stalls the bus).
 *   4. SE4 0xa90000 (firmware, mode, status), and GSI mode if needed.
 *   5. apps SMMU: stream 0xb6 (DT gpi_dma1 iommus) must have a valid stream match whose S2CR bypasses, or whose context bank does
 *      not translate (SCTLR.M 0, CBAR type 0 or 1: no nested stage 2); otherwise the GPI is not programmed (TouchProbe.cpp: apfs-37 hung once GPII 1 of the touch GPI was
 *      programmed with no match for its stream). Reads only.
 *   6. GPI 0xa00000 (GPII state reads, then a free GPII among gpii-mask 0x1f, pudding's order 1, 0, 2, 3, 4).
 *   7. The first transfer (the GPI fetches its TREs from our page and writes its events there).
 * Every wait is bounded: branches 10 ms each, GPI commands 250 ms, transfers 100 ms.
 *
 * apfs-109 freeze (audio look, right after "audio amp: next: TLMM reset pins GPIO 114, 69"): every window here came from ml_io_map
 * and the short-lived ones went back through ml_io_unmap. ml_io_map's entries are KMA_PERMANENT (osfmk/arm/io_map.c), and
 * ml_io_unmap's kmem_free of one panics in vm_map_delete ("Attempting to remove permanent VM map entry") with kernel_map locked:
 * the system stops without a readable panic (BootReset.c int-105, WujiGpu.c pgpu3). wuji_audio_gpio_read's ml_io_unmap was the
 * first one the look mode reached. All windows now come from ml_io_map_unmappable (VM_WIMG_IO), which ml_io_unmap can take back.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/errno.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#include <machine/machine_routines.h>
#include <vm/pmap.h>
#include <vm/vm_kern.h>
#include <vm/vm_kern_xnu.h>
#include "WujiLog.h"
#include "WujiAudio.h"

extern vm_offset_t ml_io_map_unmappable(vm_offset_t, vm_size_t, unsigned int);
extern void ml_io_unmap(vm_offset_t, vm_size_t);
extern ppnum_t pmap_find_phys(pmap_t pmap, addr64_t va);
/* Device-nGnRnE windows that ml_io_unmap can free (ml_io_map's are permanent: unmapping one panics; header, apfs-109). */
#define wa_map(pa, len) ml_io_map_unmappable((vm_offset_t)(pa), (vm_size_t)(len), VM_WIMG_IO)

/* ---- pudding_gpi.h (TRE and event encoders, unchanged) ---------------------------------------------------------------- */

#define PGPI_EL_SIZE       16u
#define PGPI_TRE_CHAIN     (1u << 0)
#define PGPI_TRE_IEOB      (1u << 8)
#define PGPI_TRE_IEOT      (1u << 9)
#define PGPI_TRE_BEI       (1u << 10)
#define PGPI_TRE_LINK      (1u << 11)
#define PGPI_TRE_DMA       0x10u
#define PGPI_TRE_IMM       0x11u
#define PGPI_TRE_GO        0x20u
#define PGPI_TRE_CONFIG0   0x22u
#define PGPI_I2C_WRITE     1u
#define PGPI_I2C_READ      2u
#define PGPI_EV_XFER_DONE  0x22u
#define PGPI_CODE_ERROR    16u

typedef struct {
	uint32_t w[4];
} PgpiTre;

typedef struct {
	uint8_t clk_div, t_high, t_low, t_cycle;
} PgpiI2cClock;

static inline PgpiTre
pgpi_i2c_config0(const PgpiI2cClock *c)
{
	PgpiTre t;
	t.w[0] = (uint32_t)c->t_low | ((uint32_t)c->t_high << 8) | ((uint32_t)c->t_cycle << 16) | (3u << 24);
	t.w[1] = 0;
	t.w[2] = c->clk_div & 0xfffu;
	t.w[3] = PGPI_TRE_CONFIG0 << 16 | PGPI_TRE_CHAIN;
	return t;
}

static inline PgpiTre
pgpi_i2c_go(uint32_t op, uint8_t addr, int stretch, uint32_t rx_len, int link)
{
	PgpiTre t;
	t.w[0] = (op & 0x1fu) | ((uint32_t)(addr & 0x7fu) << 8) | (stretch ? 1u << 26 : 0u);
	t.w[1] = 0;
	t.w[2] = rx_len & 0xffffffu;
	t.w[3] = PGPI_TRE_GO << 16 | (link ? PGPI_TRE_LINK : PGPI_TRE_CHAIN);
	return t;
}

static inline PgpiTre
pgpi_dma(uint64_t pa, uint32_t len)
{
	PgpiTre t;
	t.w[0] = (uint32_t)pa;
	t.w[1] = (uint32_t)(pa >> 32);
	t.w[2] = len & 0xffffffu;
	t.w[3] = PGPI_TRE_DMA << 16 | PGPI_TRE_IEOT;
	return t;
}

static inline PgpiTre
pgpi_imm(const uint8_t *data, uint32_t len)
{
	PgpiTre t = {{0, 0, len & 0xffffffu, PGPI_TRE_IMM << 16 | PGPI_TRE_IEOT}};
	for (uint32_t i = 0; i < len && i < 8; i++) {
		t.w[i / 4] |= (uint32_t)data[i] << (8 * (i % 4));
	}
	return t;
}

typedef struct {
	uint64_t tre;
	uint32_t length, code, status, type, chid;
} PgpiEvent;

static inline PgpiEvent
pgpi_event(const volatile uint32_t w[4])
{
	PgpiEvent e;
	e.tre = (uint64_t)w[0] | (uint64_t)w[1] << 32;
	e.length = w[2] & 0xffffffu;
	e.code = w[2] >> 24;
	e.status = w[3] & 0xffffu;
	e.type = (w[3] >> 16) & 0xffu;
	e.chid = w[3] >> 24;
	return e;
}

typedef struct {
	vm_offset_t regs;
	uint32_t ee_offset;
	uint32_t gpii, seid, proto;
	vm_offset_t mem;
	uint64_t mem_pa;
	uint32_t tx_wp, rx_wp;
	uint32_t ev_rp;
	uint32_t ev_wp;
	bool open;
	bool owned;
	bool quiet;
} WaGpi;

/* ---- pudding_gpi.c (the engine; unchanged but for names and the log) ------------------------------------------------- */

#define CH_CNTXT(n, k)      (0x20000u + 0x4000u * (n) + 0x80u * (k))
#define CH_QOS(n, k)        (0x2005cu + 0x4000u * (n) + 0x80u * (k))
#define CH_SCRATCH(n, k, i) (0x20060u + 0x4000u * (n) + 0x80u * (k) + 4u * (i))
#define EV_CNTXT(n)         (0x21000u + 0x4000u * (n))
#define CH_DB(n, k)         (0x22000u + 0x4000u * (n) + 0x8u * (k))
#define EV_DB(n)            (0x22100u + 0x4000u * (n))
#define CH_CMD(n)           (0x23008u + 0x4000u * (n))
#define EV_CMD(n)           (0x23010u + 0x4000u * (n))
#define TYPE_IRQ(n)         (0x23080u + 0x4000u * (n))
#define TYPE_IRQ_MSK(n)     (0x23088u + 0x4000u * (n))
#define SRC_CH_IRQ_MSK(n)   (0x23098u + 0x4000u * (n))
#define SRC_EV_IRQ_MSK(n)   (0x2309cu + 0x4000u * (n))
#define SRC_CH_IRQ_CLR(n)   (0x230a0u + 0x4000u * (n))
#define SRC_EV_IRQ_CLR(n)   (0x230a4u + 0x4000u * (n))
#define IEOB_IRQ_MSK(n)     (0x230b8u + 0x4000u * (n))
#define IEOB_IRQ_CLR(n)     (0x230c0u + 0x4000u * (n))
#define GLOB_IRQ_EN(n)      (0x23108u + 0x4000u * (n))
#define GPII_IRQ_EN(n)      (0x23120u + 0x4000u * (n))
#define INTSET(n)           (0x23180u + 0x4000u * (n))
#define MSI_LSB(n)          (0x23188u + 0x4000u * (n))
#define MSI_MSB(n)          (0x2318cu + 0x4000u * (n))
#define ERROR_LOG(n)        (0x23200u + 0x4000u * (n))
#define CNTXT_SCRATCH(n, i) (0x23400u + 0x4000u * (n) + 4u * (i))

#define CX_CONFIG     0x00u
#define CX_LENGTH     0x04u
#define CX_BASE_LSB   0x08u
#define CX_BASE_MSB   0x0cu
#define CX_RP_LSB     0x10u
#define CX_INT_MOD    0x20u
#define CX_MSI_LSB    0x28u
#define CX_MSI_MSB    0x2cu
#define CX_RPU_LSB    0x30u
#define CX_RPU_MSB    0x34u

#define OP_ALLOCATE   0u
#define OP_START      1u
#define OP_STOP       2u
#define OP_RESET      9u
#define OP_DEALLOC    10u
#define ST_ALLOCATED  1u
#define ST_STARTED    2u
#define ST_STOPPED    3u

#define RING_LEN      (64u * PGPI_EL_SIZE)
#define EV_LEN        (128u * PGPI_EL_SIZE)
#define TX_RING       0x0000u
#define RX_RING       0x0400u
#define EV_RING       0x0800u
#define TX_BUF        0x1000u
#define RX_BUF        0x1800u
#define BUF_MAX       0x800u
#define MEM_LEN       0x2000u

/* After every "next:" line: the disk log flushes about once a second. */
static void
wa_next_pause(void)
{
	IOSleep(1200);
}

static const char kEv[] __attribute__((section("__DATA_CONST,__const"))) = "ev";
static const char kCh[] __attribute__((section("__DATA_CONST,__const"))) = "ch";
static const char kOne2One[] __attribute__((section("__DATA_CONST,__const"))) = "one to one";
static const char kNotUsed[] __attribute__((section("__DATA_CONST,__const"))) = "NOT one to one: GPI not programmed";
#define PROTO_GPI       2u
#define CMD_TIMEOUT_MS  250u
#define XFER_TIMEOUT_MS 100u

static void
gpi_dcache_clean(vm_offset_t va, size_t len)
{
	uintptr_t p = (uintptr_t)va & ~(uintptr_t)63u;
	uintptr_t end = (uintptr_t)va + len;
	for (; p < end; p += 64u) {
		__asm__ volatile("dc cvac, %0" :: "r"(p) : "memory");
	}
	__asm__ volatile("dsb sy" ::: "memory");
}

static void
gpi_dcache_flush(vm_offset_t va, size_t len)
{
	uintptr_t p = (uintptr_t)va & ~(uintptr_t)63u;
	uintptr_t end = (uintptr_t)va + len;
	for (; p < end; p += 64u) {
		__asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
	}
	__asm__ volatile("dsb sy" ::: "memory");
}

static uint32_t
rd(const WaGpi *g, uint32_t off)
{
	uint32_t v = *(volatile uint32_t *)(g->regs + off - g->ee_offset);
	__asm__ volatile("dmb oshld" ::: "memory");
	return v;
}

static void
wr(const WaGpi *g, uint32_t off, uint32_t v)
{
	__asm__ volatile("dmb oshst" ::: "memory");
	*(volatile uint32_t *)(g->regs + off - g->ee_offset) = v;
	__asm__ volatile("dsb osh" ::: "memory");
}

static int
command(WaGpi *g, bool ev, uint32_t op, uint32_t chid, uint32_t state)
{
	const uint32_t n = g->gpii, cx = ev ? EV_CNTXT(n) : CH_CNTXT(n, chid);
	wr(g, ev ? EV_CMD(n) : CH_CMD(n), (op << 24) | (ev ? 0u : chid));
	uint32_t now = 0;
	for (unsigned t = 0; t < CMD_TIMEOUT_MS * 10u; t++) {
		now = (rd(g, cx + CX_CONFIG) >> 20) & 0xfu;
		if (now == state) {
			break;
		}
		delay(100);
	}
	wr(g, ev ? SRC_EV_IRQ_CLR(n) : SRC_CH_IRQ_CLR(n), ev ? 1u : (1u << chid));
	if (now != state) {
		WUJI_LOG("audio i2c: gpii %u %s %u op %u: st=%u want=%u irq=%#x log=%#x\n",
		    n, ev ? kEv : kCh, chid, op, now, state, rd(g, TYPE_IRQ(n)), rd(g, ERROR_LOG(n)));
		return ETIMEDOUT;
	}
	return 0;
}

static void
put_tre(WaGpi *g, bool rx, const PgpiTre *t)
{
	uint32_t *wp = rx ? &g->rx_wp : &g->tx_wp;
	memcpy((void *)(g->mem + (rx ? RX_RING : TX_RING) + *wp), t, sizeof(*t));
	*wp = (*wp + PGPI_EL_SIZE) % RING_LEN;
}

static void
doorbell(WaGpi *g, bool rx)
{
	const uint32_t base = rx ? RX_RING : TX_RING, wp = rx ? g->rx_wp : g->tx_wp;
	gpi_dcache_clean(g->mem + base, RING_LEN);
	wr(g, CH_DB(g->gpii, rx ? 1u : 0u), (uint32_t)(g->mem_pa + base + wp));
}

static int
wait_done(WaGpi *g, uint32_t chid, uint32_t *len)
{
	const uint32_t n = g->gpii;
	for (unsigned t = 0; t < XFER_TIMEOUT_MS * 10u; t++) {
		const uint32_t hw = (uint32_t)(rd(g, EV_CNTXT(n) + CX_RP_LSB) - (uint32_t)(g->mem_pa + EV_RING));
		if (hw == g->ev_rp) {
			delay(100);
			continue;
		}
		gpi_dcache_flush(g->mem + EV_RING, EV_LEN);
		int result = -1;
		while (g->ev_rp != hw) {
			const PgpiEvent e = pgpi_event((const volatile uint32_t *)(g->mem + EV_RING + g->ev_rp));
			if (e.type != PGPI_EV_XFER_DONE || e.code == PGPI_CODE_ERROR) {
				WUJI_LOG("audio i2c: ev type=%#x ch=%u code=%u st=%#x len=%u\n", e.type, e.chid, e.code, e.status, e.length);
			}
			if (e.type == PGPI_EV_XFER_DONE && e.chid == chid && result < 0) {
				result = (e.code == PGPI_CODE_ERROR) ? EIO : 0;
				*len = e.length;
			}
			g->ev_rp = (g->ev_rp + PGPI_EL_SIZE) % EV_LEN;
			g->ev_wp = (g->ev_wp + PGPI_EL_SIZE) % EV_LEN;
		}
		wr(g, EV_DB(n), (uint32_t)(g->mem_pa + EV_RING + g->ev_wp));
		wr(g, IEOB_IRQ_CLR(n), 1);
		if (result >= 0) {
			return result;
		}
	}
	WUJI_LOG("audio i2c: gpii %u ch %u timeout (irq=%#x log=%#x tx=%u rx=%u)\n", n, chid, rd(g, TYPE_IRQ(n)), rd(g, ERROR_LOG(n)),
	    (rd(g, CH_CNTXT(n, 0)) >> 20) & 0xfu, (rd(g, CH_CNTXT(n, 1)) >> 20) & 0xfu);
	return ETIMEDOUT;
}

static int
wa_gpi_open(WaGpi *g, uint64_t block_pa, uint32_t block_len, uint32_t ee_offset, uint32_t gpii, uint32_t seid, uint32_t proto)
{
	const vm_offset_t regs = g->regs, mem = g->mem;
	const uint64_t mem_pa = g->mem_pa;
	const bool quiet = g->quiet;
	bzero(g, sizeof(*g));
	g->ee_offset = ee_offset;
	g->gpii = gpii;
	g->seid = seid;
	g->proto = proto;
	g->quiet = quiet;
	g->regs = regs ? regs : wa_map(block_pa, block_len);
	if (!g->regs) {
		return ENOMEM;
	}
	g->mem = mem;
	g->mem_pa = mem_pa;
	const uint32_t n = gpii;
	if ((((rd(g, CH_CNTXT(n, 0)) | rd(g, CH_CNTXT(n, 1)) | rd(g, EV_CNTXT(n))) >> 20) & 0xfu) != 0) {
		return EBUSY;
	}
	g->owned = true;
	if (!g->mem) {
		/* WujiSoccpStart.c's contiguous allocation and physical address (kvtophys is not used by any wuji file). Kept for good:
		 * a later open reuses it. */
		if (kmem_alloc_contig(kernel_map, &g->mem, MEM_LEN, PAGE_MASK, 0, 0, KMA_DATA | KMA_ZERO | KMA_PERMANENT,
		    VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS || !g->mem) {
			g->mem = 0;
			return ENOMEM;
		}
		g->mem_pa = ptoa_64(pmap_find_phys(kernel_pmap, (addr64_t)g->mem));
		if (!g->mem_pa || g->mem_pa >= (1ULL << 36)) {
			WUJI_LOG("audio i2c: bad mem_pa=%#llx\n", (unsigned long long)g->mem_pa);
			return ENOMEM;
		}
	}
	bzero((void *)g->mem, MEM_LEN);
	gpi_dcache_clean(g->mem, MEM_LEN);

	wr(g, TYPE_IRQ_MSK(n), 0x4fu);
	wr(g, IEOB_IRQ_MSK(n), 1);
	wr(g, SRC_CH_IRQ_MSK(n), 3);
	wr(g, SRC_EV_IRQ_MSK(n), 1);
	wr(g, GLOB_IRQ_EN(n), 0xf);
	wr(g, GPII_IRQ_EN(n), 0xf);
	wr(g, MSI_LSB(n), 0);
	wr(g, MSI_MSB(n), 0);
	wr(g, CNTXT_SCRATCH(n, 0), 0);
	wr(g, CNTXT_SCRATCH(n, 1), 0);
	wr(g, INTSET(n), 1);
	wr(g, ERROR_LOG(n), 0);

	int e = command(g, true, OP_ALLOCATE, 0, ST_ALLOCATED);
	if (e) {
		return e;
	}
	const uint64_t ev = g->mem_pa + EV_RING;
	wr(g, EV_CNTXT(n) + CX_CONFIG, (PGPI_EL_SIZE << 24) | (1u << 16) | 2u);
	wr(g, EV_CNTXT(n) + CX_LENGTH, EV_LEN);
	wr(g, EV_CNTXT(n) + CX_BASE_LSB, (uint32_t)ev);
	wr(g, EV_CNTXT(n) + CX_BASE_MSB, (uint32_t)(ev >> 32));
	wr(g, EV_DB(n) + 4, (uint32_t)(ev >> 32));
	wr(g, EV_CNTXT(n) + CX_INT_MOD, 0);
	wr(g, EV_CNTXT(n) + CX_MSI_LSB, 0);
	wr(g, EV_CNTXT(n) + CX_MSI_MSB, 0);
	wr(g, EV_CNTXT(n) + CX_RPU_LSB, 0);
	wr(g, EV_CNTXT(n) + CX_RPU_MSB, 0);
	g->ev_wp = EV_LEN - PGPI_EL_SIZE;
	wr(g, EV_DB(n), (uint32_t)(ev + g->ev_wp));

	for (uint32_t k = 0; k < 2 && !e; k++) {
		const uint64_t ring = g->mem_pa + (k ? RX_RING : TX_RING);
		e = command(g, false, OP_ALLOCATE, k, ST_ALLOCATED);
		if (e) {
			break;
		}
		wr(g, CH_CNTXT(n, k) + CX_CONFIG, (PGPI_EL_SIZE << 24) | ((k ? 0u : 1u) << 3) | PROTO_GPI);
		wr(g, CH_CNTXT(n, k) + CX_LENGTH, RING_LEN);
		wr(g, CH_CNTXT(n, k) + CX_BASE_LSB, (uint32_t)ring);
		wr(g, CH_CNTXT(n, k) + CX_BASE_MSB, (uint32_t)(ring >> 32));
		wr(g, CH_DB(n, k) + 4, (uint32_t)(ring >> 32));
		wr(g, CH_SCRATCH(n, k, 0), ((1u - k) << 16) | ((proto & 0xfu) << 4) | (seid & 7u));
		wr(g, CH_SCRATCH(n, k, 1), 0);
		wr(g, CH_SCRATCH(n, k, 2), 0);
		wr(g, CH_SCRATCH(n, k, 3), 0);
		wr(g, CH_QOS(n, k), 1);
	}
	for (uint32_t k = 0; k < 2 && !e; k++) {
		e = command(g, false, OP_START, k, ST_STARTED);
	}
	if (!quiet || e) {
		WUJI_LOG("audio i2c: open gpii=%u se=%u pa=%#llx err=%d\n", n, seid, (unsigned long long)g->mem_pa, e);
	}
	g->open = (e == 0);
	return e;
}

static int
wa_gpi_i2c(WaGpi *g, const PgpiI2cClock *clk, uint8_t addr, const uint8_t *w, unsigned nw, uint8_t *r, unsigned nr)
{
	if (!g->open || nw > BUF_MAX || nr > BUF_MAX || (!nw && !nr)) {
		return EINVAL;
	}
	uint32_t len = 0;
	int e = 0;
	bool config = true;
	if (nw) {
		PgpiTre t = pgpi_i2c_config0(clk);
		put_tre(g, false, &t);
		t = pgpi_i2c_go(PGPI_I2C_WRITE, addr, nr != 0, 0, 0);
		put_tre(g, false, &t);
		if (nw <= 8) {
			t = pgpi_imm(w, nw);
		} else {
			memcpy((void *)(g->mem + TX_BUF), w, nw);
			gpi_dcache_clean(g->mem + TX_BUF, BUF_MAX);
			t = pgpi_dma(g->mem_pa + TX_BUF, nw);
		}
		put_tre(g, false, &t);
		doorbell(g, false);
		e = wait_done(g, 0, &len);
		config = false;
	}
	if (!e && nr) {
		gpi_dcache_flush(g->mem + RX_BUF, BUF_MAX);
		PgpiTre t = pgpi_dma(g->mem_pa + RX_BUF, nr);
		put_tre(g, true, &t);
		if (config) {
			t = pgpi_i2c_config0(clk);
			put_tre(g, false, &t);
		}
		t = pgpi_i2c_go(PGPI_I2C_READ, addr, 0, nr, 1);
		put_tre(g, false, &t);
		doorbell(g, true);
		doorbell(g, false);
		e = wait_done(g, 1, &len);
		gpi_dcache_flush(g->mem + RX_BUF, BUF_MAX);
		memcpy(r, (const void *)(g->mem + RX_BUF), nr);
	}
	return e;
}

static void
wa_gpi_close(WaGpi *g)
{
	if (!g->regs || !g->owned) {
		return;
	}
	const uint32_t n = g->gpii;
	if (g->open) {
		for (uint32_t k = 0; k < 2; k++) {
			(void)command(g, false, OP_STOP, k, ST_STOPPED);
			(void)command(g, false, OP_RESET, k, ST_ALLOCATED);
		}
	}
	for (uint32_t k = 0; k < 2; k++) {
		wr(g, CH_CMD(n), (OP_DEALLOC << 24) | k);
		delay(1000);
		wr(g, SRC_CH_IRQ_CLR(n), 1u << k);
	}
	(void)command(g, true, OP_RESET, 0, ST_ALLOCATED);
	wr(g, EV_CMD(n), OP_DEALLOC << 24);
	delay(1000);
	wr(g, SRC_EV_IRQ_CLR(n), 1);
	wr(g, TYPE_IRQ_MSK(n), 0);
	wr(g, IEOB_IRQ_MSK(n), 0);
	wr(g, SRC_CH_IRQ_MSK(n), 0);
	wr(g, SRC_EV_IRQ_MSK(n), 0);
	wr(g, GLOB_IRQ_EN(n), 0);
	wr(g, GPII_IRQ_EN(n), 0);
	wr(g, INTSET(n), 0);
	g->open = g->owned = false;
}

/* ---- TLMM (pandora_amp.c:136-148 pa_gpio) ---------------------------------------------------------------------------- */

#define WA_TLMM_PA  0x0f100000u   /* TouchProbe.cpp: pins 0x1000 apart from 0x0f100000; 0x0f0xxxxx hangs the bus */

static uint32_t
io_rd(vm_offset_t b, uint32_t o)
{
	uint32_t v = *(volatile uint32_t *)(b + o);
	__asm__ volatile ("dmb oshld" ::: "memory");
	return v;
}

static void
io_wr(vm_offset_t b, uint32_t o, uint32_t v)
{
	__asm__ volatile ("dmb oshst" ::: "memory");
	*(volatile uint32_t *)(b + o) = v;
	__asm__ volatile ("dsb osh" ::: "memory");
}

uint32_t
wuji_audio_gpio_read(unsigned n, uint32_t *io)
{
	vm_offset_t t = wa_map(WA_TLMM_PA + n * 0x1000u, 0x1000);
	if (!t) {
		return 0xffffffffu;
	}
	const uint32_t ctl = io_rd(t, 0);
	if (io) *io = io_rd(t, 4);
	ml_io_unmap(t, 0x1000);
	return ctl;
}

void
wuji_audio_gpio(unsigned n, unsigned func, unsigned pull, unsigned ma, int out)
{
	vm_offset_t t = wa_map(WA_TLMM_PA + n * 0x1000u, 0x1000);
	if (!t) {
		return;
	}
	const uint32_t old = io_rd(t, 0);
	if (out >= 0) {
		io_wr(t, 4, out ? 2u : 0u);
	}
	uint32_t ctl = old & ~0x3ffu;
	ctl |= pull | (func << 2) | ((ma / 2 - 1) << 6) | (out >= 0 ? 0x200u : 0u);
	if (ctl & (1u << 11)) {
		ctl |= 1u << 12;     /* an eGPIO: claim it for the TLMM, as pinctrl-msm does */
	}
	io_wr(t, 0, ctl);
	WUJI_LOG("audio: GPIO %u control %#x -> %#x (io %#x)\n", n, old, io_rd(t, 0), io_rd(t, 4));
	ml_io_unmap(t, 0x1000);
}

/* ---- the bus ------------------------------------------------------------------------------------------------------- */

#define WA_GCC_VOTE_PA   0x00152000u     /* GCC 0x52000 page: wrapper 1's vote at +0x008 (pudding_battery.c PB_GCC_PA) */
#define WA_GCC_VOTE      0x008u
#define WA_VOTE_BITS     ((0xfu << 18) | (1u << 26))   /* wrapper 1 core 18-19, m_axi 20, s_ahb 21; SE4 26 (SE5 is 27) */
#define WA_GCC_BR_PA     0x00123000u     /* the wrapper 1 branches at GCC 0x23140-0x2315c (pandora_amp.c pg_vote) */
#define WA_GCC_SE_PA     0x00118000u     /* GCC 0x18000 page: the wrapper 1 SE branches */
#define WA_GCC_SE4_CBCR  0x3ccu          /* SE4 branch 0x183cc: wuji ClockDxe.efi gcc_qupv3_wrap1_s4_clk 0x83cc (+0x10000); header */
#define WA_SMMU_PA       0x15000000u     /* apps_smmu (TouchProbe.cpp kSmmu) */
#define WA_GPI_SID       0xb6u           /* DT gpi_dma1 iommus <&apps_smmu 0xb6 0> */
#define WA_SE_PA         0x00a90000u
#define WA_GPI_PA        0x00a00000u
#define WA_GPI_LEN       0x60000u
#define WA_GPI_EE        0x10000u
#define WA_GPII_MASK     0x1fu
#define WA_SE_ID         4u
#define WA_PROTO_I2C     3u
#define WA_SDA           36u
#define WA_SCL           37u

static WaGpi wa_gpi;
static vm_offset_t wa_vote_page;
static uint32_t wa_vote_before;
static const PgpiI2cClock wa_clk __attribute__((section("__DATA_CONST,__const"))) = {2, 5, 11, 22};   /* 400 kHz from 19.2 MHz */

/* One branch's CLK_OFF (bit 31) awaited, 10 ms at most. */
static bool
branch_on(vm_offset_t page, uint32_t page_pa, uint32_t off)
{
	for (unsigned t = 0; t < 10000 && (io_rd(page, off) & 0x80000000u); t++) {
		delay(1);
	}
	const uint32_t v = io_rd(page, off);
	if (v & 0x80000000u) {
		WUJI_LOG("audio i2c: GCC branch %#x stays off (%#x): SE4 and the GPI not touched\n", page_pa - 0x100000u + off, v);
		return false;
	}
	return true;
}

/* The wrapper 1 branches (pandora_amp.c pg_vote: core 2x, core, m_ahb, s_ahb), then SE4's own (pg_vote checks SE5's 0x18508). */
static bool
branches_on(void)
{
	static const uint32_t br[4] __attribute__((section("__DATA_CONST,__const"))) = {0x15c, 0x148, 0x140, 0x144};
	vm_offset_t b = wa_map(WA_GCC_BR_PA, 0x1000);
	if (!b) {
		return false;
	}
	bool on = true;
	for (unsigned i = 0; i < 4 && on; i++) {
		on = branch_on(b, WA_GCC_BR_PA, br[i]);
	}
	ml_io_unmap(b, 0x1000);
	if (!on) {
		return false;
	}
	b = wa_map(WA_GCC_SE_PA, 0x1000);
	if (!b) {
		return false;
	}
	on = branch_on(b, WA_GCC_SE_PA, WA_GCC_SE4_CBCR);
	ml_io_unmap(b, 0x1000);
	return on;
}

/*
 * Stream 0xb6 (the GPI's) in the apps SMMU, reads only (TouchProbe.cpp smmuDump's reads): true when a valid stream match takes it and
 * its S2CR bypasses (type 1), or sends it to a context bank whose SCTLR.M is 0 (apfs-39: SMR 3 = 0xb6 -> S2CR 3 -> bank 3, sctlr 0xe0).
 * Anything else (no match, a fault type, a translating bank) and the GPI is not programmed: its fetches would fault or stall.
 */
static bool
gpi_stream_ok(void)
{
	vm_offset_t s = wa_map(WA_SMMU_PA, 0x1000);
	if (!s) {
		return false;
	}
	uint32_t nsmr = io_rd(s, 0x20) & 0xffu;
	const uint32_t idr1 = io_rd(s, 0x24);
	if (nsmr > 128u) {
		nsmr = 128u;   /* SMR 0x800 + 4i and S2CR 0xc00 + 4i stay inside the page */
	}
	uint32_t smr = 0, s2cr = 0, i = 0;
	for (; i < nsmr; i++) {
		smr = io_rd(s, 0x800u + 4u * i);
		if ((smr & 0x80000000u) && ((WA_GPI_SID ^ smr) & ~(smr >> 16) & 0x7fffu) == 0) {
			s2cr = io_rd(s, 0xc00u + 4u * i);
			break;
		}
	}
	ml_io_unmap(s, 0x1000);
	if (i == nsmr) {
		WUJI_LOG("audio i2c: SMMU: no stream match for %#x (%u SMRs): GPI not programmed\n", WA_GPI_SID, nsmr);
		return false;
	}
	const uint32_t type = (s2cr >> 16) & 3u, cb = s2cr & 0xffu;
	uint32_t sctlr = 0, cbar = 0;
	bool ok = type == 1u;
	if (type == 0u && cb < (idr1 & 0xffu)) {
		/* SMMUv2: GR1 one page in (CBAR n at +4n); context banks from (1 << (NUMPAGENDXB + 1)) pages on, one page each
		 * (TouchProbe.cpp smmuDump). One to one only for a stage-2 bank (CBAR type 0) or a stage-1 bank with stage 2 bypassed
		 * (type 1, apfs-39's cbar 0x1f000) whose SCTLR.M is 0: type 2 faults, type 3 nests a translating stage 2. */
		const uint32_t page = (idr1 & 0x80000000u) ? 0x10000u : 0x1000u, banks = page << (((idr1 >> 28) & 7u) + 1u);
		vm_offset_t r = wa_map(WA_SMMU_PA + page, 0x1000);
		vm_offset_t c = r ? wa_map(WA_SMMU_PA + banks + cb * page, 0x1000) : 0;
		if (c) {
			cbar = io_rd(r, 4u * cb);
			sctlr = io_rd(c, 0);
			ml_io_unmap(c, 0x1000);
			ok = !(sctlr & 1u) && ((cbar >> 16) & 3u) <= 1u;
		}
		if (r) {
			ml_io_unmap(r, 0x1000);
		}
	}
	WUJI_LOG("audio i2c: SMMU sid %#x: SMR %u = %#x, S2CR %#x (type %u, bank %u, cbar %#x, sctlr %#x): %s\n", WA_GPI_SID, i, smr, s2cr,
	    type, cb, cbar, sctlr, ok ? kOne2One : kNotUsed);
	return ok;
}

/* Linux geni_se_select_gpi_mode, with geni_se_irq_clear's writes first (TouchProbe.cpp seInit). */
static void
se_select_gpi(vm_offset_t se)
{
	io_wr(se, 0x618, 0xffffffffu);                     /* SE_GENI_M_IRQ_CLEAR */
	io_wr(se, 0x648, 0xffffffffu);                     /* SE_GENI_S_IRQ_CLEAR */
	io_wr(se, 0xc44, 0xffffffffu);                     /* SE_DMA_TX_IRQ_CLR */
	io_wr(se, 0xd44, 0xffffffffu);                     /* SE_DMA_RX_IRQ_CLR */
	io_wr(se, 0xe1c, 0);                               /* SE_IRQ_EN */
	io_wr(se, 0x644, io_rd(se, 0x644) & ~1u);          /* SE_GENI_S_IRQ_EN: S_CMD_DONE_EN off */
	io_wr(se, 0x614, io_rd(se, 0x614) & ~(1u | (1u << 26) | (1u << 27) | (1u << 30)));   /* M_CMD_DONE, RX WM, RX LAST, TX WM */
	io_wr(se, 0x258, 1);                               /* SE_GENI_DMA_MODE_EN */
	io_wr(se, 0xe18, io_rd(se, 0xe18) | 0xfu);         /* SE_GSI_EVENT_EN: DMA RX/TX, GENI M/S events */
}

int
wuji_audio_i2c_open(void)
{
	if (wa_gpi.open) {
		return 0;
	}
	/* Pins: SDA/SCL to the QUP function (1, as every QUP pin pandora and wuji's touch drive) unless already muxed away from GPIO. */
	WUJI_LOG("audio i2c: next: TLMM GPIO %u, %u %#x\n", WA_SDA, WA_SCL, WA_TLMM_PA + WA_SDA * 0x1000u);
	wa_next_pause();
	uint32_t io = 0;
	const uint32_t sda = wuji_audio_gpio_read(WA_SDA, &io), scl = wuji_audio_gpio_read(WA_SCL, NULL);
	WUJI_LOG("audio i2c: pins before: GPIO %u %#x (io %#x), GPIO %u %#x\n", WA_SDA, sda, io, WA_SCL, scl);
	if (((sda >> 2) & 0xfu) == 0) wuji_audio_gpio(WA_SDA, 1, 3, 2, -1);
	if (((scl >> 2) & 0xfu) == 0) wuji_audio_gpio(WA_SCL, 1, 3, 2, -1);
	/* Clocks: our votes added to what is there (taken back by close). */
	WUJI_LOG("audio i2c: next: GCC wrapper 1 vote %#x\n", WA_GCC_VOTE_PA + WA_GCC_VOTE);
	wa_next_pause();
	if (!wa_vote_page && !(wa_vote_page = wa_map(WA_GCC_VOTE_PA, 0x1000))) {
		return ENOMEM;
	}
	wa_vote_before = io_rd(wa_vote_page, WA_GCC_VOTE);
	io_wr(wa_vote_page, WA_GCC_VOTE, wa_vote_before | WA_VOTE_BITS);
	WUJI_LOG("audio i2c: next: GCC wrapper 1 branches %#x-%#x, SE4 branch %#x (vote now %#x)\n", WA_GCC_BR_PA + 0x140u,
	    WA_GCC_BR_PA + 0x15cu, WA_GCC_SE_PA + WA_GCC_SE4_CBCR, io_rd(wa_vote_page, WA_GCC_VOTE));
	wa_next_pause();
	if (!branches_on()) {
		wuji_audio_i2c_close();
		return EIO;
	}
	/* The SE: I2C firmware, idle, and its FIFO state (pandora's SE5 had FIFO_IF_DISABLE set: GSI only). */
	WUJI_LOG("audio i2c: next: SE4 %#x\n", WA_SE_PA);
	wa_next_pause();
	vm_offset_t se = wa_map(WA_SE_PA, 0x4000);
	if (!se) {
		wuji_audio_i2c_close();
		return ENOMEM;
	}
	const uint32_t fw = io_rd(se, 0x68), ifdis = io_rd(se, 0x64), status = io_rd(se, 0x40);
	WUJI_LOG("audio i2c: SE4 fw %#x if_disable %#x dma_mode %#x status %#x gsi_ev %#x m_irq_en %#x\n", fw, ifdis, io_rd(se, 0x258),
	    status, io_rd(se, 0xe18), io_rd(se, 0x614));
	int err = 0;
	if (((fw >> 8) & 0xffu) != WA_PROTO_I2C) {
		err = ENODEV;           /* no I2C firmware in the SE: loading QUP firmware is not done here */
	} else if (status & 1u) {
		err = EBUSY;            /* a command is running: someone else drives this bus */
	} else if (!(ifdis & 1u) && ((io_rd(se, 0x258) & 1u) == 0 || (io_rd(se, 0xe18) & 0xfu) != 0xfu)) {
		/* review: DMA_MODE_EN alone is also the SE-DMA mode a boot stage may leave; GSI needs its events too (Linux
		 * geni_se_select_mode(GENI_GPI_DMA) always writes both), else every transfer times out. */
		se_select_gpi(se);
	}
	ml_io_unmap(se, 0x4000);
	if (err) {
		WUJI_LOG("audio i2c: SE4 not usable: %d\n", err);
		wuji_audio_i2c_close();
		return err;
	}
	WUJI_LOG("audio i2c: next: apps SMMU %#x (stream %#x: SMR/S2CR/bank reads)\n", WA_SMMU_PA, WA_GPI_SID);
	wa_next_pause();
	if (!gpi_stream_ok()) {
		wuji_audio_i2c_close();
		return ENXIO;
	}
	static const uint32_t order[5] __attribute__((section("__DATA_CONST,__const"))) = {1, 0, 2, 3, 4};
	WUJI_LOG("audio i2c: next: gpi-dma %#x + %#x\n", WA_GPI_PA, WA_GPI_LEN);
	wa_next_pause();
	err = EBUSY;
	for (unsigned i = 0; i < 5 && err == EBUSY; i++) {
		if (WA_GPII_MASK & (1u << order[i])) {
			err = wa_gpi_open(&wa_gpi, WA_GPI_PA, WA_GPI_LEN, WA_GPI_EE, order[i], WA_SE_ID, WA_PROTO_I2C);
		}
	}
	if (err) {
		wuji_audio_i2c_close();
	}
	return err;
}

int
wuji_audio_i2c(uint8_t addr, const uint8_t *w, unsigned nw, uint8_t *r, unsigned nr)
{
	static bool announced;
	if (!announced && wa_gpi.open) {
		announced = true;
		WUJI_LOG("audio i2c: next: first transfer, GPII %u (TREs and events in %#llx)\n", wa_gpi.gpii,
		    (unsigned long long)wa_gpi.mem_pa);
		wa_next_pause();
	}
	return wa_gpi_i2c(&wa_gpi, &wa_clk, addr, w, nw, r, nr);
}

void
wuji_audio_i2c_close(void)
{
	wa_gpi_close(&wa_gpi);
	if (wa_vote_page) {
		io_wr(wa_vote_page, WA_GCC_VOTE, io_rd(wa_vote_page, WA_GCC_VOTE) & ~(WA_VOTE_BITS & ~wa_vote_before));
	}
}
