/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * wuji Wi-Fi: Qualcomm WCN7860 "Peach v2" (PCI 17cb:110e) on PCIe0 (pcie@1c00000), boot argument bit wuji-f 0x2.
 *
 * Derived from UniXNU-pudding scripts/pudding_wifi.c (GPL-2.0-only, Xiaomi 17 = the same SM8850 + WCN7860 board wiring), so this file
 * keeps pudding's licence. Everything below is pudding's sequence with wuji's names; each block cites the pudding lines it copies.
 * wuji's Android devicetree (captures/wuji-gpu/wuji.dts) matches pudding's in every value used here:
 *   pcie@1c00000 L26513: parf 0x1c00000/0x3000, phy 0x1c06000/0x2000, dm_core 0x4_0000_0000, iatu 0x4_1000_0000, pcie_sm 0x1d07000,
 *     ranges MEM32 0x40300000+0x3d00000, phy-power-down 0x440, phy-status 0x414 bit 7, ep-latency 10 ms, target Gen3,
 *     phy-sequence 199/199, sm-seq 13/13, branch-seq 7/7 equal to pudding's NezhaPcieData.h (WujiWifiPcieData.h, script-checked);
 *     iommu-map RID 0x100 -> apps_smmu SID 0x1401; pcie_crm crm@1d01000 "qcom,pcie-crm-v3" (common 0x1d05e00).
 *   qcom,cnss-peach@b0000000 L40434: wlan-en GPIO 16, sw-ctrl 18, wlan-sw-ctrl 19, host-sol 204, dev-sol 205; PERST 102,
 *     CLKREQ 103 (pcie0_clk_req_n), WAKE 104; rails (apps_rsc_drv2 resource names) L3G_E0 1.2 V io12, L3K_E1 1.2 V ant-share,
 *     L2G_E0 1.8 V aon, S2J_E1 0.892 V dig, S8F_E0 1.876 V rfa1, S7F_E0 1.328 V rfa2, S1J_E1 0.892 V cx.
 *
 * Bits of wuji-f (the only boot argument; default off, nothing runs without 0x2):
 * Sub-bits 0x10000/0x20000 (2026-12-16: USB options moved to 0x1000-0x4000, so these are Wi-Fi's again; earlier note: a USB
 * audit boot must not silently turn Wi-Fi into survey-only, nor USB_FAST start the Wi-Fi firmware/bus mastering); renumber here
 * if the lead's wuji-f map gives them to another feature.
 *   0x2        milestone 1: read-only survey (GCC PCIe0 GDSC/BCRs, TLMM pins, apps SMMU match for SID 0x1401), then rails + pins,
 *              PCIe state manager, PHY GDSC, CESTA perf vote, PHY sequence, link training, bus 1 enumeration, the endpoint's
 *              vendor/device id (must be 0x110e17cb), BAR0 at 0x40400000 (memory decode on, bus mastering off) and the MHI/BHI
 *              registers there (MHI version, execution environment: PBL = 0 expected). The endpoint never masters the bus.
 *              apfs-107 passed all of it (console-wuji.txt: "MHI reglen 0x100 ... BHI ee 0", "milestone 1 PASS" at 124.802); the
 *              USB live log only lost those lines, so it looked like a stall at the first BAR0 read.
 *   0x10000    (with 0x2) survey only: stop before the first write.
 *   0x20000    (with 0x2) the official stack (docs/zh/porting/network.md): this file is the board's hardware layer for
 *              WujiWifiProbe.cpp (UniXNU-sheng WifiProbe.cpp over Ath12kWifi nw_abi.h), through the C API in WujiWifi.h: an own
 *              apps SMMU context for SID 0x1401 (pudding wifi_dma_locked with the ArmSmmu4K kit in package/adreno) over a wired,
 *              normal non-cacheable DMA arena (default 96 MiB at IOVA 0x20000000, sheng's window size; wifi-dma-mib 48..128),
 *              bus mastering only after that attach, configuration space for cfg_read/cfg_write, and a health check (SMMU
 *              faults, link, BAR0/command restored when the endpoint's core reset cleared them). MHI, BHI/BHIe, QMI and the
 *              network belong to Ath12kWifi; pudding's own BHI SBL loader (WujiWifiMhiFirmware.c, apfs-110 "milestone 2a")
 *              is no longer called from here.
 * Log lines start with "wuji wifi:"; before each new register region "wuji wifi: next: first access to <name> at <pa>" and a 20 ms
 * pause (b5; 1.2 s until apfs-120, so that the line reached the USB console before the access). Every region has passed since
 * apfs-107; a hang in a new region may now leave its line unsent (the Gunyah watchdog resets 30 s later). The USB live log drops
 * lines under load: read the console capture before calling something a hang.
 * Every BAR0 access first passes wifi_bar_gate(): link up (ELBI XMLH_LINK_UP, LNKSTA DLLLA, PARF LTSSM still L0) and the
 * endpoint's Memory Space Enable, and once (logged) BAR0/BAR1, PMCSR D0, iATU region 2 and the root port's memory decode.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/errno.h>
#include <mach/mach_time.h>
#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <kern/counter.h>
#include <pexpert/pexpert.h>
#include <vm/pmap.h>
#include <vm/vm_kern.h>
#include <vm/vm_kern_xnu.h>     /* xnu-12377 declares kmem_alloc_contig and KMA_* here (as WujiSoccpStart.c) */
#include <arm/caches_internal.h>
#include "WujiLog.h"
#include "WujiWifiPcieData.h"
#include "WujiWifi.h"
#include "ArmSmmu4KStreams.h"
#include "WujiWcnPower.h"
#include "Sm8850Platform/Sm8850Rpmh.h"
#include "Sm8850Platform/Sm8850GeniUart.h"   /* sm8850_apps_smmu_lock */

/* VM counters for the arena's log lines (b6: no free count was ever logged; vm_resident.c, vm_compressor.c). */
extern unsigned int vm_page_free_count, vm_page_free_target, vm_page_free_min, vm_page_free_reserved, vm_page_speculative_count,
    vm_page_active_count, vm_page_inactive_count, vm_page_wire_count;
extern uint32_t vm_compressor_pool_size(void);   /* VM_PAGE_COMPRESSOR_COUNT */
SCALABLE_COUNTER_DECLARE(vm_page_purgeable_count);
extern ppnum_t pmap_find_phys(pmap_t, addr64_t);
extern void pmap_set_cache_attributes(ppnum_t, unsigned int);
extern vm_offset_t ml_io_map_unmappable(vm_offset_t, vm_size_t, unsigned int);
/* The ArmSmmu4K kit (package/adreno) comes with the GPU objects, or is compiled for this file when the build has no GPU firmware. */

volatile int32_t wuji_wifi_stats[8];   /* [0] phase (negative: failed in it), [1] error, [2] cfg id, [3] gen<<8|width, [4] EE,
                                          [5] BHI status, [6] SMMU bank, [7] MHISTATUS */

#define WIFI_CONST __attribute__((section("__DATA_CONST,__const")))
#define WIFI_TRY(expr) do { int err_ = (expr); if (err_) return err_; } while (0)
/* The step name lives in __DATA_CONST, as WUJI_LOG's formats. */
#define WIFI_STEP(s) do { static const char step_[] WIFI_CONST = s; wifi_step = step_; } while (0)

/* ---- windows (pudding_wifi.c:408-419, wuji DT addresses; the apps RSC and cmd-db belong to Sm8850Platform/Sm8850Rpmh.c) ---- */
enum { W_GCC, W_PARF, W_PHY, W_SM, W_CRM, W_COMMON, W_DBI, W_ATU, W_CFG, W_BAR, W_SMMU, W_EN, W_SW, W_PERST, W_SOL,
       W_NWIN };
struct wifi_window { uint64_t pa; uint32_t bytes; char name[20]; };
static const struct wifi_window wifi_windows[W_NWIN] WIFI_CONST = {
    {0x00100000, 0xb0000, "GCC"},           {0x01c00000, 0x3000, "PCIe0 PARF"},
    {0x01c06000, 0x2000, "PCIe0 PHY"},      {0x01d07000, 0x7000, "PCIe0 state manager"},
    {0x01d01000, 0x2000, "PCIe CRM"},       {WUJI_WIFI_CRM_COMMON_PA, WUJI_WIFI_CRM_COMMON_BYTES, "PCIe CRM common"},
    {0x400000000, 0x10000, "PCIe0 DBI"},    {0x410000000, 0x1000, "PCIe0 iATU"},
    {0x400100000, 0x4000, "PCIe0 bus 1 cfg"}, {0x40400000, 0x200000, "Peach BAR0"},
    {0x15000000, 0x100000, "apps SMMU"},    {0x0f110000, 0x1000, "TLMM 16 WLAN_EN"},
    {0x0f112000, 0x2000, "TLMM 18-19 SW_CTRL"}, {0x0f166000, 0x3000, "TLMM 102-104 PCIe0"},
    {0x0f1cc000, 0x2000, "TLMM 204-205 SOL"},
};
static vm_offset_t wifi_va[W_NWIN];
static int wifi_fault;
static unsigned wifi_phase, wifi_msi_cap, wifi_pm_cap, wifi_pcie_cap;
static unsigned wifi_ltssm_up = ~0u, wifi_bar_checked;   /* PARF LTSSM state read at link-up; BAR0 decode path checked once */
static const char *wifi_step;
static uint32_t wifi_flags;
struct wifi_dma_state;
static struct wifi_dma_state *wifi_dmas;   /* the stack's arena and context; heap, lives for the boot */
static struct wifi_dma_state *wifi_early;  /* wuji_wifi_reserve_early's arena and tables until wuji_wifi_board_dma takes them */
static int wifi_dma_health(void);

static void
wifi_sleep(void *unused, unsigned us)
{
	(void)unused;
	if (us >= 1000) IOSleep(us / 1000);
	else IODelay(us);
}

static uint64_t
wifi_now(void *unused)
{
	(void)unused;
	uint64_t ns;
	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns / 1000;
}

/* Mapped on first use, with its name logged first and 20 ms after it (b5: was 1.2 s for the USB console; apfs-107 ran every region
 * ~20 ms apart, and every region has passed on apfs-107..120, so the last line no longer has to name a hanging region); mapping alone
 * touches nothing. Device-nGnRnE (VM_WIMG_IO); the mapping is checked to translate to the window's own pa (AT, no device access). */
static int
wifi_map(unsigned index)
{
	if (wifi_va[index]) return 0;
	const struct wifi_window *w = &wifi_windows[index];
	WUJI_LOG("wuji wifi: next: first access to %s at %#llx (%s)\n", w->name, w->pa, wifi_step);
	IOSleep(20);
	vm_offset_t va = ml_io_map_unmappable((vm_offset_t)w->pa, w->bytes, VM_WIMG_IO);
	if (!va) return ENOMEM;
	ppnum_t page = pmap_find_phys(kernel_pmap, (addr64_t)va);
	if (page != (ppnum_t)atop_64(w->pa)) {
		WUJI_LOG("wuji wifi: %s mapping %#lx -> page %#x, not pa %#llx: not used\n", w->name, (unsigned long)va, page, w->pa);
		return EFAULT;
	}
	wifi_va[index] = va;
	return 0;
}

static int wifi_bar_gate(void);

/* pudding_wifi.c:85-107 fuxi_gpu_access + 511-524 wifi_access. */
static int
wifi_access(unsigned window, size_t off, uint64_t *value, unsigned write, unsigned wide)
{
	size_t bytes = wide ? 8 : 4;
	if (wifi_fault) return EIO;
	if ((off & (bytes - 1)) || off > wifi_windows[window].bytes - bytes) return EINVAL;
	WIFI_TRY(wifi_map(window));
	if (window == W_BAR) WIFI_TRY(wifi_bar_gate());   /* right before every BAR0 access, after the first-access pause */
	uintptr_t va = wifi_va[window] + off;
	if (write) {
		__asm__ volatile("dsb st" ::: "memory");
		if (wide) *(volatile uint64_t *)va = *value;
		else *(volatile uint32_t *)va = (uint32_t)*value;
		__asm__ volatile("dsb sy" ::: "memory");
	} else {
		if (wide) *value = *(volatile uint64_t *)va;
		else *value = *(volatile uint32_t *)va;
		__asm__ volatile("dsb ld" ::: "memory");
	}
	return 0;
}

/* pudding_wifi.c:527-558. */
static int wifi_rd(unsigned w, size_t o, uint32_t *v)
{
	uint64_t value = 0;
	int err = wifi_access(w, o, &value, 0, 0);
	*v = (uint32_t)value;
	return err;
}
static int wifi_wr(unsigned w, size_t o, uint32_t v)
{
	uint64_t value = v;
	return wifi_access(w, o, &value, 1, 0);
}
static int wifi_modify(unsigned w, size_t o, uint32_t clear, uint32_t set)
{
	uint32_t value;
	WIFI_TRY(wifi_rd(w, o, &value));
	return wifi_wr(w, o, (value & ~clear) | set);
}
static int wifi_poll(unsigned w, size_t o, uint32_t mask, uint32_t want, unsigned ms)
{
	uint64_t end = wifi_now(NULL) + ms * 1000ull;
	do {
		uint32_t value;
		if (w == W_BAR) WIFI_TRY(wifi_dma_health());
		WIFI_TRY(wifi_rd(w, o, &value));
		if (value != 0xffffffffu && (value & mask) == want) return 0;
		wifi_sleep(NULL, 1000);
	} while (wifi_now(NULL) < end);
	return ETIMEDOUT;
}

/* pudding_wifi.c:560-567: TLMM CTL pull [1:0], func [5:2], drive [8:6], OE [9]; IO bit 1 = output value. */
static int wifi_pin(unsigned w, size_t off, unsigned mux, unsigned pull, unsigned drive, int output)
{
	if (output >= 0) WIFI_TRY(wifi_modify(w, off + 4, 2, output ? 2 : 0));
	return wifi_modify(w, off, 0x3ff, pull | mux << 2 | drive << 6 | (output >= 0 ? 1u << 9 : 0));
}

/* ---- RPMh: the WCN7860 supplies and RF clock through the shared owner (WujiWcnPower.c, sheng WcnPower.h shape), PCIe's MX vote
 * through the apps RSC DRV 2 owner (Sm8850Platform/Sm8850Rpmh.c: sheng QcomRpmh.c encoder, this file's former bounded CMD_STATUS
 * poll, one lock for every voter: TouchProbe.cpp, WujiBt.cpp, WujiSoccpStart.c, WujiAudioPas.c). */
static const char wifi_lmx[] WIFI_CONST = "lmx.lvl";
/* Logged by the survey (reads only): the WCN set WujiWcnPower.c votes (L6K_E1 is Bluetooth's antenna LDO) and the MX level. */
static const char wifi_survey_names[10][8] WIFI_CONST = {
    "L3G_E0", "L3K_E1", "L2G_E0", "S2J_E1", "S8F_E0", "S7F_E0", "S1J_E1", "L6K_E1", "C1A_E0", "lmx.lvl",
};

/* ---- survey: reads only ---- */
static const uint32_t wifi_gcc_regs[6] WIFI_CONST = {0x6b000, 0x6b004, 0x6c000, 0x6c004, 0x6c01c, 0x5214c};
struct wifi_pin_ref { uint8_t window; uint16_t off; uint16_t gpio; };
static const struct wifi_pin_ref wifi_pins[8] WIFI_CONST = {
    {W_EN, 0, 16}, {W_SW, 0, 18}, {W_SW, 0x1000, 19}, {W_PERST, 0, 102}, {W_PERST, 0x1000, 103}, {W_PERST, 0x2000, 104},
    {W_SOL, 0, 204}, {W_SOL, 0x1000, 205},
};

static int
wifi_survey(void)
{
	uint32_t v[6];
	WIFI_STEP("survey: GCC");
	for (unsigned i = 0; i < 6; i++) WIFI_TRY(wifi_rd(W_GCC, wifi_gcc_regs[i], &v[i]));
	WUJI_LOG("wuji wifi: gcc pcie0 bcr %#x gdsc? %#x phy-gdsc %#x/%#x phy-bcr %#x vote 0x5214c %#x\n", v[0], v[1], v[2], v[3], v[4], v[5]);
	WIFI_STEP("survey: TLMM");
	for (unsigned i = 0; i < 8; i++) {
		uint32_t ctl, io;
		WIFI_TRY(wifi_rd(wifi_pins[i].window, wifi_pins[i].off, &ctl));
		WIFI_TRY(wifi_rd(wifi_pins[i].window, wifi_pins[i].off + 4u, &io));
		WUJI_LOG("wuji wifi: gpio %u ctl %#x (func %u pull %u drive %u oe %u) io %#x\n", wifi_pins[i].gpio, ctl, (ctl >> 2) & 15u,
		    ctl & 3u, (ctl >> 6) & 7u, (ctl >> 9) & 1u, io);
	}
	/* pudding_wifi.c:879-907 wifi_dma_locked's reads, and TouchProbe.cpp smmuDump: is SID 0x1401 matched already, is a slot free. */
	WIFI_STEP("survey: apps SMMU");
	uint32_t scr0, id0, id1, id2;
	WIFI_TRY(wifi_rd(W_SMMU, 0, &scr0));
	WIFI_TRY(wifi_rd(W_SMMU, 0x20, &id0));
	WIFI_TRY(wifi_rd(W_SMMU, 0x24, &id1));
	WIFI_TRY(wifi_rd(W_SMMU, 0x28, &id2));
	unsigned slots = id0 & 255, matched = ~0u, free_slot = ~0u, valid = 0;
	uint32_t match_s2cr = 0;
	for (unsigned s = 0; s < slots && s < 128; s++) {
		uint32_t smr;
		WIFI_TRY(wifi_rd(W_SMMU, 0x800 + s * 4, &smr));
		if (!(smr & 1u << 31)) {if (free_slot == ~0u) free_slot = s; continue;}
		valid++;
		if (((0x1401u ^ smr) & ~(smr >> 16) & 0x7fff) == 0 && matched == ~0u) {
			matched = s;
			WIFI_TRY(wifi_rd(W_SMMU, 0xc00 + s * 4, &match_s2cr));
		}
	}
	WUJI_LOG("wuji wifi: smmu sCR0 %#x idr0 %#x idr1 %#x idr2 %#x; %u valid SMRs, SID 0x1401 SMR %d (-1: unmatched) S2CR %#x, "
	    "first free slot %d\n", scr0, id0, id1, id2, valid, (int)matched, match_s2cr, (int)free_slot);
	/* Reviewer addition (reads only: RSC DRV2 id, cmd-db copy, in Sm8850Rpmh.c): every resource the WCN owner and milestone 1 vote,
	 * so a survey-only boot shows a missing name before any write. Slave 4 = VRM, 3 = ARC. */
	WIFI_STEP("survey: cmd-db");
	int db = 0;
	for (unsigned i = 0; db != ENODEV && db != ENOMEM && i < 10; i++) {
		QcomRpmhResource r = {0};
		db = wuji_rpmh_find(wifi_survey_names[i], &r);
		WUJI_LOG("wuji wifi: cmd-db %s: %d addr %#x slave %u levels %u\n", wifi_survey_names[i], db, r.address, WUJI_RPMH_SLAVE(r.address),
		    r.level_count);
	}
	if (db == ENODEV || db == ENOMEM) WUJI_LOG("wuji wifi: cmd-db/RSC not usable: %d (milestone 1 would stop at its first RPMh vote)\n", db);
	return 0;
}

/* ---- milestone 1: power, PCIe0, endpoint ---- */

/* pudding_wifi.c:568-599 wifi_power. */
static int
wifi_power(void)
{
	WIFI_STEP("board power");
	WIFI_TRY(wifi_pin(W_PERST, 0, 0, 1, 0, 0));
	WIFI_TRY(wifi_pin(W_EN, 0, 0, 1, 0, 0));
	wifi_sleep(NULL, 5000);
	/* The WCN supplies and RF clock (WujiWcnPower.c): voted here when Bluetooth has not already, then WLAN_EN below (rails, then
	 * enable, as apfs-107..117). Bluetooth's BT_EN is not touched. */
	WIFI_TRY(wuji_wcn_power_get(WUJI_WCN_WLAN));
	WIFI_TRY(wifi_modify(W_SW, 0, 0x3c, 1u << 2));        /* gpio18 wcn_sw_ctrl (cnss_wlan_sw_ctrl) */
	WIFI_TRY(wifi_modify(W_SW, 0x1000, 0x3c, 1u << 2));   /* gpio19 wcn_sw (cnss_wlan_sw_ctrl_wl_cx) */
	WIFI_TRY(wifi_pin(W_SOL, 0, 0, 1, 1, 0));             /* gpio204 host-sol: pull down, 4 mA, low */
	WIFI_TRY(wifi_pin(W_SOL, 0x1000, 0, 0, 0, -1));       /* gpio205 dev-sol: input */
	WIFI_TRY(wifi_pin(W_PERST, 0x1000, 1, 3, 0, -1));     /* gpio103 pcie0_clk_req_n, pull up */
	WIFI_TRY(wifi_pin(W_PERST, 0x2000, 0, 3, 0, -1));     /* gpio104 WAKE, pull up */
	WIFI_TRY(wifi_pin(W_EN, 0, 0, 3, 7, 1));              /* gpio16 cnss_wlan_en_active: pull up, 16 mA, high */
	wifi_sleep(NULL, 60000);   /* sheng WifiProbe.cpp: 60 ms after WLAN_EN high (pwrseq-qcom-wcn 50 ms); the 1.2 s pauses hid it */
	wifi_phase = 1;
	WUJI_LOG("wuji wifi: rails on, WLAN_EN high\n");
	return 0;
}

/* pudding_wifi.c:601-633 wifi_cesta: CRM v3 HW DRV0 RC0 PERF_OL vote; every other resource and node vote is copied as it is. */
static int
wifi_cesta(unsigned perf)
{
	uint32_t cfg, enabled, update, busy;
	WIFI_STEP("CESTA v3");
	WIFI_TRY(wifi_rd(W_COMMON, 0x0c, &enabled));
	WIFI_TRY(wifi_rd(W_COMMON, 4, &cfg));
	WUJI_LOG("wuji wifi: CESTA enabled %#x config %#x\n", enabled, cfg);
	unsigned resources = (cfg >> 6) & 15, nodes = (cfg >> 26) & 31;
	unsigned states = cfg & 15, channels = (cfg >> 4) & 3;
	if (!enabled || enabled == 0xffffffffu || channels != 2 || states < 2 || states > 5 ||
	    resources < 1 || resources > 2 || nodes > 16 || perf > 5 ||
	    (nodes && 0xb0 + (nodes - 1) * 0x2c + 0x14 + states * 4 > 0x370)) return ENOTSUP;
	WIFI_TRY(wifi_rd(W_CRM, 0x374, &update));
	WIFI_TRY(wifi_rd(W_CRM, 0x370, &busy));
	if (update & ~3u || update == 3 || (busy & ~3u)) return EBUSY;
	unsigned old = update == 2 ? 1 : 0, target = update ? old ^ 1 : 0;
	for (unsigned type = 0; type < 2; type++) {
		unsigned n = type ? nodes : resources, base = type ? 0xb0 : 0;
		for (unsigned r = 0; r < n; r++) for (unsigned s = 0; s < states; s++) {
			uint32_t value;
			size_t off = base + r * 0x2c + s * 4;
			WIFI_TRY(wifi_rd(W_CRM, off + old * 0x14, &value));
			if (!type && !r && s < 2) value = perf;
			WIFI_TRY(wifi_wr(W_CRM, off + target * 0x14, value));
		}
	}
	WIFI_TRY(wifi_wr(W_CRM, 0x374, 1u << target));
	return wifi_poll(W_CRM, 0x370, 1u << target, 1u << target, 10);
}

/* pudding_wifi.c:635-656 wifi_pcie_resources. */
static int
wifi_pcie_resources(void)
{
	WIFI_STEP("PCIe state manager");
	WIFI_TRY(wifi_wr(W_SM, 0x1040, 0));
	WIFI_TRY(wifi_wr(W_SM, 0x1048, 0));
	for (unsigned i = 0; i < sizeof(wuji_wifi_sm_seq) / 4; i++) WIFI_TRY(wifi_wr(W_SM, 4 * i, wuji_wifi_sm_seq[i]));
	for (unsigned i = 0; i < sizeof(wuji_wifi_sm_branch) / 4; i++) WIFI_TRY(wifi_wr(W_SM, 0x1000 + 4 * i, wuji_wifi_sm_branch[i]));
	WIFI_TRY(wifi_modify(W_SM, 0x1090, 0, 1));
	WIFI_TRY(wuji_rpmh_arc(wifi_lmx, 384, NULL));   /* GCC's mx provider init-voltage-level */
	WIFI_STEP("PCIe PHY GDSC");
	WIFI_TRY(wifi_modify(W_GCC, 0x6c000, 0xfff002, 0x222000));
	WIFI_TRY(wifi_modify(W_GCC, 0x5214c, 4, 0));
	WIFI_TRY(wifi_poll(W_GCC, 0x6c004, 1u << 16, 1u << 16, 10));
	WIFI_TRY(wifi_modify(W_GCC, 0x6c000, 0, 1u << 11));
	WIFI_TRY(wifi_cesta(4));   /* DT target Gen3 -> performance level 4 */
	wifi_phase = 2;
	return 0;
}

/* pudding_wifi.c:658-671. */
static int
wifi_atu(unsigned region, uint32_t type, uint64_t base, uint64_t end, uint64_t target)
{
	unsigned off = region * 0x200;
	WIFI_TRY(wifi_wr(W_ATU, off, type));
	WIFI_TRY(wifi_wr(W_ATU, off + 8, (uint32_t)base));
	WIFI_TRY(wifi_wr(W_ATU, off + 12, (uint32_t)(base >> 32)));
	WIFI_TRY(wifi_wr(W_ATU, off + 16, (uint32_t)end));
	WIFI_TRY(wifi_wr(W_ATU, off + 20, (uint32_t)target));
	WIFI_TRY(wifi_wr(W_ATU, off + 24, (uint32_t)(target >> 32)));
	WIFI_TRY(wifi_wr(W_ATU, off + 4, 1u << 31));
	return wifi_poll(W_ATU, off + 4, 1u << 31, 1u << 31, 10);
}

/* pudding_wifi.c:673-684: the controller's BDF-to-SID table index (PCIe CRC8). */
static unsigned wifi_sid_hash(unsigned bdf)
{
	unsigned crc = 0;
	for (int shift = 8; shift >= 0; shift -= 8) {
		crc ^= (bdf >> shift) & 255;
		for (unsigned i = 0; i < 8; i++) crc = (crc << 1) ^ ((crc & 128) ? 7 : 0);
		crc &= 255;
	}
	return crc;
}

/* pudding_wifi.c:686-708. */
static int
wifi_core_preset(uint32_t capability)
{
	unsigned offset = 0x100, gen = capability & 15, lanes = (capability >> 4) & 63;
	WIFI_TRY(wifi_modify(W_DBI, 0x8bc, 0, 1));
	for (unsigned visited = 0; offset && visited < 64; visited++) {
		uint32_t header;
		if ((offset & 3) || offset < 0x100 || offset > 0xfc0) return EINVAL;
		WIFI_TRY(wifi_rd(W_DBI, offset, &header));
		if (!header || header == 0xffffffffu) break;
		unsigned id = header & 65535;
		if ((id == 0x19 && gen >= 3) || (id == 0x26 && gen >= 4)) {
			unsigned first = id == 0x19 ? 12 : 32, step = id == 0x19 ? 2 : 4;
			for (unsigned i = 0; i < lanes; i += step) WIFI_TRY(wifi_wr(W_DBI, offset + first + i / step * 4, 0x55555555));
		}
		unsigned next = header >> 20;
		if (next && next <= offset) return EINVAL;
		offset = next;
	}
	return wifi_modify(W_DBI, 0x8bc, 1, 0);
}

/* pudding_wifi.c:710-749: every MSI/MSI-X off and INTx masked before anything else on the endpoint. */
static int
wifi_mask_interrupts(void)
{
	uint32_t value, next;
	WIFI_TRY(wifi_rd(W_CFG, 4, &value));
	WIFI_TRY(wifi_wr(W_CFG, 4, (value & 0xfffbu) | 0x400));
	wifi_msi_cap = 0;
	wifi_pm_cap = 0;
	wifi_pcie_cap = 0;
	if (value & 0x100000) {
		WIFI_TRY(wifi_rd(W_CFG, 0x34, &next));
		next &= 255;
		uint64_t visited = 0;
		for (unsigned n = 0; next && n < 48; n++) {
			if ((next & 3) || next < 0x40 || next > 0xfc || visited & 1ull << (next / 4)) return EINVAL;
			visited |= 1ull << (next / 4);
			WIFI_TRY(wifi_rd(W_CFG, next, &value));
			uint32_t masked = value;
			if ((value & 255) == 5) {
				if (wifi_msi_cap) return EINVAL;
				wifi_msi_cap = next;
				masked &= ~(1u << 16);
			}
			if ((value & 255) == 0x11) masked = (masked & ~(1u << 31)) | 1u << 30;
			if ((value & 255) == 1 && !wifi_pm_cap) wifi_pm_cap = next;   /* power management: PMCSR at +4 */
			if ((value & 255) == 0x10 && !wifi_pcie_cap) wifi_pcie_cap = next;   /* PCI Express: nw_board cfg offsets with bit 31 */
			if (masked != value) {
				WIFI_TRY(wifi_wr(W_CFG, next, masked));
				uint32_t check;
				WIFI_TRY(wifi_rd(W_CFG, next, &check));
				if (check != masked) return EIO;
			}
			next = (value >> 8) & 255;
		}
		if (next) return EINVAL;
	}
	WIFI_TRY(wifi_rd(W_CFG, 4, &value));
	return (value & 0x404) == 0x400 ? 0 : EIO;
}

/* pudding_wifi.c:751-845 wifi_pcie_link, with the id, link and BAR logged. */
static int
wifi_pcie_link(void)
{
	uint32_t value;
	WIFI_STEP("PCIe core reset");
	WIFI_TRY(wifi_modify(W_GCC, 0x6b000, 0, 1));
	WIFI_TRY(wifi_modify(W_GCC, 0x6c01c, 0, 1));
	wifi_sleep(NULL, 1000);
	WIFI_TRY(wifi_modify(W_GCC, 0x6c01c, 1, 0));
	WIFI_TRY(wifi_modify(W_GCC, 0x6b000, 1, 0));
	wifi_sleep(NULL, 1000);
	WIFI_STEP("PCIe PARF");
	WIFI_TRY(wifi_wr(W_PARF, 0x1000, 4));
	WIFI_TRY(wifi_modify(W_PARF, 0x40, 1, 0));
	WIFI_TRY(wifi_wr(W_PARF, 0, 0x365e));
	WIFI_TRY(wifi_modify(W_PARF, 0x174, 0, 1u << 4));
	WIFI_TRY(wifi_wr(W_PARF, 0x22c, 0));   /* polling only: no unhandled PCIe interrupts */
	WIFI_TRY(wifi_wr(W_PARF, 0x508, 0));
	WIFI_TRY(wifi_wr(W_PARF, 0x350, 0));
	WIFI_TRY(wifi_wr(W_PARF, 0x354, 4));
	WIFI_TRY(wifi_wr(W_PARF, 0x634, 0x10000000));
	WIFI_TRY(wifi_wr(W_PARF, 0x638, 4));
	WIFI_TRY(wifi_wr(W_PARF, 0x358, 0));
	WIFI_TRY(wifi_wr(W_PARF, 0x35c, 0x80000000));
	WIFI_TRY(wifi_modify(W_PARF, 0x1a8, 1u << 31, 0));
	WIFI_TRY(wifi_modify(W_PARF, 0x1a4, 1, 0));
	WIFI_TRY(wifi_modify(W_PARF, 0x4a0, 1, 0));
	WIFI_STEP("PCIe PHY sequence");
	WIFI_TRY(wifi_wr(W_PHY, 0x440, 3));   /* qcom,phy-power-down-offset */
	for (unsigned i = 0; i < WUJI_WIFI_PHY_SEQ_COUNT; i++)   /* every DT delay is 0 */
		WIFI_TRY(wifi_wr(W_PHY, wuji_wifi_phy_seq[i][0], wuji_wifi_phy_seq[i][1]));
	wifi_sleep(NULL, 1000);
	if (wifi_poll(W_PHY, 0x414, 1u << 7, 0, 100)) {   /* qcom,phy-status-offset/-bit */
		uint32_t st = 0;
		(void)wifi_rd(W_PHY, 0x414, &st);
		WUJI_LOG("wuji wifi: PHY not ready: status %#x\n", st);
		return ETIMEDOUT;
	}
	wifi_sleep(NULL, 10000);   /* qcom,ep-latency 10 ms */
	WIFI_STEP("PCIe DBI");
	WIFI_TRY(wifi_modify(W_DBI, 0x714, 0, 1u << 5));
	WIFI_TRY(wifi_modify(W_DBI, 0x80c, 0x1f00, 1u << 8));
	WIFI_TRY(wifi_rd(W_DBI, 0x7c, &value));
	for (unsigned gen = 3; gen <= (value & 15) && gen <= 4; gen++) {
		WIFI_TRY(wifi_modify(W_DBI, 0x890, 3u << 24, (gen - 3) << 24));
		WIFI_TRY(wifi_modify(W_DBI, 0x8a8, 0xffff00, 0));
		WIFI_TRY(wifi_modify(W_DBI, 0x890, 1, 0));
		WIFI_TRY(wifi_modify(W_DBI, 0x8ac, 31, 0));
	}
	WIFI_TRY(wifi_core_preset(value));
	WIFI_TRY(wifi_modify(W_DBI, 0x9c, 15, 3));   /* target link speed Gen3 */
	WIFI_TRY(wifi_rd(W_DBI, 0x78, &value));
	WIFI_TRY(wifi_wr(W_DBI, 0x78, (value & 0x8fff) | 0x5000));
	WIFI_TRY(wifi_modify(W_PARF, 0x2c4, 1, 0));
	wifi_sleep(NULL, 100000);   /* qcom_ep_reset_deassert: PERST# low for at least 100 ms (sheng WifiProbe.cpp IOSleep(100)) */
	WIFI_TRY(wifi_pin(W_PERST, 0, 0, 1, 0, 1));   /* PERST# released */
	wifi_sleep(NULL, 1000);
	WIFI_STEP("PCIe link training");
	WIFI_TRY(wifi_modify(W_PARF, 0x1b0, 0, 1u << 8));
	if (wifi_poll(W_DBI, 0xf28, 0x400, 0x400, 100) || wifi_poll(W_DBI, 0x80, 1u << 29, 1u << 29, 100)) {
		uint32_t ltssm = 0, lnk = 0;
		(void)wifi_rd(W_PARF, 0x1b0, &ltssm);
		(void)wifi_rd(W_DBI, 0x80, &lnk);
		WUJI_LOG("wuji wifi: link not up: PARF LTSSM %#x link status %#x\n", ltssm, lnk);
		return ETIMEDOUT;
	}
	WIFI_TRY(wifi_rd(W_DBI, 0x80, &value));
	uint32_t ltssm;
	WIFI_TRY(wifi_rd(W_PARF, 0x1b0, &ltssm));
	wifi_ltssm_up = ltssm & 0x3f;   /* the L0 encoding as this controller reports it (DWC: 0x11) */
	wifi_bar_checked = 0;
	wuji_wifi_stats[3] = (int32_t)((((value >> 16) & 15) << 8) | ((value >> 20) & 63));
	WUJI_LOG("wuji wifi: PCIe Gen%u x%u, PARF LTSSM %#x\n", (value >> 16) & 15, (value >> 20) & 63, ltssm);
	WIFI_TRY(wifi_modify(W_DBI, 0x80, 0xffff0003u, 0));   /* no ASPM until MHI PM exists */
	WIFI_TRY(wifi_wr(W_DBI, 0xb40, 20));
	WIFI_TRY(wifi_modify(W_PARF, 0x2c48, 0, 9));
	for (unsigned i = 0; i < 256; i++) WIFI_TRY(wifi_wr(W_PARF, 0x2000 + 4 * i, 0));
	WIFI_TRY(wifi_wr(W_PARF, 0x2000 + 4 * wifi_sid_hash(0x100), 0x01000100));   /* BDF 01:00.0 -> SID base + 1 = 0x1401 */
	WIFI_TRY(wifi_modify(W_PARF, 0x2c00, 1, 0));
	WIFI_TRY(wifi_atu(0, 4, 0x400100000, 0x40010ffff, 0x01000000));   /* CFG0, bus 1 only */
	WIFI_TRY(wifi_atu(2, 0, 0x40300000, 0x43ffffff, 0x40300000));     /* the DT's 32-bit MEM range */
	WIFI_STEP("Peach endpoint");
	WIFI_TRY(wifi_rd(W_CFG, 0, &value));
	wuji_wifi_stats[2] = (int32_t)value;
	WUJI_LOG("wuji wifi: bus 1 device 0: vendor %#x device %#x\n", value & 0xffff, value >> 16);
	if (value != 0x110e17cb) return ENODEV;
	WIFI_TRY(wifi_mask_interrupts());
	if (wifi_pm_cap) {   /* a reset endpoint is in D0; were it not, BAR0 would not decode (PCIe: D3hot -> D0 takes 10 ms) */
		uint32_t pmcsr;
		WIFI_TRY(wifi_rd(W_CFG, wifi_pm_cap + 4, &pmcsr));
		if (pmcsr & 3) {
			WUJI_LOG("wuji wifi: endpoint in D%u (PMCSR %#x at %#x): to D0\n", pmcsr & 3, pmcsr, wifi_pm_cap + 4);
			WIFI_TRY(wifi_wr(W_CFG, wifi_pm_cap + 4, pmcsr & ~0x8003u));   /* PME_Status (RW1C) left alone */
			wifi_sleep(NULL, 10000);
		}
	}
	WIFI_TRY(wifi_rd(W_CFG, 4, &value));
	WIFI_TRY(wifi_wr(W_CFG, 4, value & 0xfff8));
	uint32_t bar, size;
	WIFI_TRY(wifi_rd(W_CFG, 0x10, &bar));
	if ((bar & 7) != 4) return ENOTSUP;
	WIFI_TRY(wifi_wr(W_CFG, 0x10, 0xffffffffu));
	WIFI_TRY(wifi_rd(W_CFG, 0x10, &size));
	WIFI_TRY(wifi_wr(W_CFG, 0x10, bar));
	if ((size & ~15u) != 0xffe00000u) return ENOTSUP;
	WIFI_TRY(wifi_wr(W_CFG, 0x10, 0x40400000 | (bar & 15)));
	WIFI_TRY(wifi_wr(W_CFG, 0x14, 0));
	WIFI_TRY(wifi_rd(W_CFG, 0x18, &bar));
	if (bar & 1) return ENOTSUP;
	WIFI_TRY(wifi_wr(W_CFG, 0x18, 0x40300000 | (bar & 15)));
	if ((bar & 6) == 4) WIFI_TRY(wifi_wr(W_CFG, 0x1c, 0));
	WIFI_TRY(wifi_wr(W_DBI, 0x18, 0x00010100));
	WIFI_TRY(wifi_wr(W_DBI, 0x20, 0x43f04030));
	WIFI_TRY(wifi_wr(W_DBI, 0x24, 0x0000fff0));
	WIFI_TRY(wifi_rd(W_DBI, 4, &value));
	WIFI_TRY(wifi_wr(W_DBI, 4, (value & 0xffff) | 6));
	WIFI_TRY(wifi_rd(W_CFG, 4, &value));
	WIFI_TRY(wifi_wr(W_CFG, 4, (value & 0xfffb) | 2));   /* memory decode on, bus mastering still off */
	wifi_phase = 3;
	return 0;
}

/* Called by wifi_access before every BAR0 access, after its window's first-access pause. Root-port registers first (local: they
 * answer with the link down), then the endpoint's config space (only with the link up), and the outbound path once:
 *   PARF 0x1b0 LTSSM [5:0] (still the link-up state or DWC L0 0x11), DBI ELBI_SYS_STTS 0xf28 bit 10 XMLH_LINK_UP, DBI LNKCTL/STA
 *   0x80 bit 29 DLLLA (as wifi_pcie_link's training poll), each retried for 20 ms (a Recovery pass); the endpoint's command
 *   register: Memory Space Enable. Once: BAR0/BAR1 = 0x40400000/0, PMCSR D0, iATU region 2 enabled MEM 0x40300000-0x43ffffff
 *   -> 0x40300000, root port memory decode on and its window covering BAR0. Anything else: no BAR access, Wi-Fi stops. */
/* The root-port half of the gate (also the health check's first step): link up in all three views, retried for ms (a Recovery pass;
 * the health check waits longer, for an endpoint core reset the stack itself starts). */
static int
wifi_link_ok(uint32_t *ltssm, uint32_t *elbi, uint32_t *link, unsigned ms)
{
	uint64_t end = wifi_now(NULL) + ms * 1000ull;
	for (;;) {
		WIFI_TRY(wifi_rd(W_PARF, 0x1b0, ltssm));
		WIFI_TRY(wifi_rd(W_DBI, 0xf28, elbi));
		WIFI_TRY(wifi_rd(W_DBI, 0x80, link));
		unsigned state = *ltssm & 0x3f;
		if (*elbi != ~0u && (*elbi & 0x400) && *link != ~0u && (*link & 1u << 29) && (state == 0x11 || state == wifi_ltssm_up))
			return 0;
		if (wifi_now(NULL) >= end) {
			WUJI_LOG("wuji wifi: BAR0 gate: link down: PARF LTSSM %#x (%#x at link-up) ELBI %#x LNKSTA %#x; no BAR0 access\n",
			    *ltssm, wifi_ltssm_up, *elbi, *link);
			wifi_fault = 1;
			return ENETDOWN;
		}
		wifi_sleep(NULL, 1000);
	}
}

static int
wifi_bar_gate(void)
{
	uint32_t ltssm = 0, elbi = 0, link = 0, cmd = 0;
	WIFI_TRY(wifi_link_ok(&ltssm, &elbi, &link, 20));
	WIFI_TRY(wifi_rd(W_CFG, 4, &cmd));
	if (cmd == ~0u || !(cmd & 2)) {
		WUJI_LOG("wuji wifi: BAR0 gate: endpoint memory space off: cmd/status %#x (LTSSM %#x LNKSTA %#x); no BAR0 access\n", cmd,
		    ltssm, link);
		wifi_fault = 1;
		return EIO;
	}
	if (wifi_bar_checked) return 0;
	uint32_t id, bar0, bar1, pmcsr = ~0u, ctrl1, ctrl2, base, limit, target, rc, sec, window;
	WIFI_TRY(wifi_rd(W_CFG, 0, &id));
	WIFI_TRY(wifi_rd(W_CFG, 0x10, &bar0));
	WIFI_TRY(wifi_rd(W_CFG, 0x14, &bar1));
	if (wifi_pm_cap) WIFI_TRY(wifi_rd(W_CFG, wifi_pm_cap + 4, &pmcsr));
	WUJI_LOG("wuji wifi: BAR0 gate: PARF LTSSM %#x ELBI %#x LNKSTA %#x; endpoint %#x cmd/status %#x BAR0 %#x BAR1 %#x PMCSR %#x\n",
	    ltssm, elbi, link, id, cmd, bar0, bar1, pmcsr);
	WIFI_TRY(wifi_rd(W_ATU, 0x400, &ctrl1));
	WIFI_TRY(wifi_rd(W_ATU, 0x404, &ctrl2));
	WIFI_TRY(wifi_rd(W_ATU, 0x408, &base));
	WIFI_TRY(wifi_rd(W_ATU, 0x410, &limit));
	WIFI_TRY(wifi_rd(W_ATU, 0x414, &target));
	WIFI_TRY(wifi_rd(W_DBI, 4, &rc));
	WIFI_TRY(wifi_rd(W_DBI, 0x1c, &sec));
	WIFI_TRY(wifi_rd(W_DBI, 0x20, &window));
	WUJI_LOG("wuji wifi: BAR0 gate: iATU2 ctrl %#x/%#x %#x-%#x -> %#x; root port cmd/status %#x sec status %#x window %#x\n", ctrl1,
	    ctrl2, base, limit, target, rc, sec >> 16, window);
	if (id != 0x110e17cb || (bar0 & ~15u) != 0x40400000u || bar1 || (pmcsr != ~0u && (pmcsr & 3)) || (ctrl1 & 31) ||
	    !(ctrl2 & 1u << 31) || base != 0x40300000u || limit != 0x43ffffffu || target != 0x40300000u || !(rc & 2) ||
	    ((window & 0xfff0) << 16) > 0x40400000u || ((window & 0xfff00000u) | 0xfffff) < 0x405fffffu) {
		WUJI_LOG("wuji wifi: BAR0 gate: decode path not as programmed; no BAR0 access\n");
		wifi_fault = 1;
		return EIO;
	}
	wifi_bar_checked = 1;
	return 0;
}

/* The MHI registers (Linux drivers/bus/mhi/common.h): MHIREGLEN 0, MHIVER 8, MHICFG 0x10, BHIOFF 0x28, BHIEOFF 0x2c,
 * MHICTRL 0x38, MHISTATUS 0x48 (state in 15:8); BHI EXECENV +0x28, STATUS +0x2c, ERRCODE +0x30, SERIALNU +0x40, MSMHWID0 +0x4c. */
static int
wifi_mhi_peek(void)
{
	uint32_t len, ver, cfg, bhi, bhie, ctrl, status;
	WIFI_STEP("Peach BAR0 MHI registers");
	WIFI_TRY(wifi_rd(W_BAR, 0x0, &len));
	WIFI_TRY(wifi_rd(W_BAR, 0x8, &ver));
	WIFI_TRY(wifi_rd(W_BAR, 0x10, &cfg));
	WIFI_TRY(wifi_rd(W_BAR, 0x28, &bhi));
	WIFI_TRY(wifi_rd(W_BAR, 0x2c, &bhie));
	WIFI_TRY(wifi_rd(W_BAR, 0x38, &ctrl));
	WIFI_TRY(wifi_rd(W_BAR, 0x48, &status));
	wuji_wifi_stats[7] = (int32_t)status;
	WUJI_LOG("wuji wifi: MHI reglen %#x ver %#x cfg %#x bhi %#x bhie %#x ctrl %#x status %#x (state %u)\n", len, ver, cfg, bhi, bhie,
	    ctrl, status, (status >> 8) & 0xff);
	if ((bhi & 3) || bhi < 0x100 || bhi > wifi_windows[W_BAR].bytes - 0x70) return EINVAL;
	uint32_t ee, st, code, serial, hwid;
	WIFI_TRY(wifi_rd(W_BAR, bhi + 0x28, &ee));
	WIFI_TRY(wifi_rd(W_BAR, bhi + 0x2c, &st));
	WIFI_TRY(wifi_rd(W_BAR, bhi + 0x30, &code));
	WIFI_TRY(wifi_rd(W_BAR, bhi + 0x40, &serial));
	WIFI_TRY(wifi_rd(W_BAR, bhi + 0x4c, &hwid));
	wuji_wifi_stats[4] = (int32_t)ee;
	wuji_wifi_stats[5] = (int32_t)st;
	WUJI_LOG("wuji wifi: BHI ee %u (0 PBL, 1 SBL, 2 AMSS) status %#x errcode %#x serial %#x msm-hwid %#x\n", ee, st, code, serial, hwid);
	return 0;
}

/* ---- the stack's DMA: own SMMU context for SID 0x1401 (pudding_wifi.c:454-466, 847-1000) over a wired arena ----
 * apfs-110 proved this context with a 9.1 MiB contiguous arena (bank 79, BHI SBL through it). Ath12kWifi needs sheng's window size
 * (96 MiB default, 48..128 MiB: sheng NativeUfs.cpp wifi-dma-mib; "the former 48 MiB window exhausted before HTC startup"), and one
 * contiguous request that large this late in the boot is the likely failure (board study R2; apfs-121 found 0 runs at 94.5 s).
 * b7 (the official way, sheng NativeUfs.cpp:1279-1380 reserves its window at storage start): wuji_wifi_reserve_early takes the
 * arena at 36.6 s, right after the 1 GiB GPU pool (same API, 295 ms), 2 MiB-aligned contiguous first, else VA-contiguous wired pages.
 * Either way the table builder gets the arena's physically contiguous runs (1 for the contiguous one). */
#define WIFI_DMA_LIMIT   0x30000000ull   /* leaf budget: 256 MiB of IOVA above WUJI_WIFI_IOVA; the arena stays below */
#define WIFI_TABLE_BYTES 0x50000u        /* 128 MiB of 4K leaves: 1 root + 1 level 2 + 64 level 3 = 66 of these 80 pages */
#define WIFI_RANGES_MAX  32768u          /* 128 MiB of 4K pages. ArmSmmu4KBuild's alias loop is quadratic in the range count, but
                                          * with equal attributes its first test fails at once: ~3e8 cheap steps for 96 MiB of single
                                          * pages (apfs-113 got 24568 runs; 8192 forced the contiguous 96 MiB try, which failed: 12) */

struct wifi_dma_state {
	ArmSmmu4KIo io;
	ArmSmmu4KConfig tcfg;
	ArmSmmu4KResult tres;
	ArmSmmu4KContextConfig ctx;
	ArmSmmu4KStreamState stream;
	ArmSmmu4KStreamResult sres;
	vm_offset_t arena, tables;
	uint64_t tables_pa, context_offset, check_at, gr1;
	size_t bytes;
	uint32_t context_control;
	unsigned bank, slot, ranges, contig, early;   /* early: arena from wuji_wifi_reserve_early */
};
static unsigned wifi_restored;    /* times the health check put a cleared BAR0/command back (sheng WifiProbe.cpp linkRecover) */

static int wifi_smmu_read32(void *c, size_t o, uint32_t *v) {(void)c; return wifi_rd(W_SMMU, o, v);}
static int wifi_smmu_write32(void *c, size_t o, uint32_t v) {(void)c; return wifi_wr(W_SMMU, o, v);}
static int wifi_smmu_read64(void *c, size_t o, uint64_t *v) {(void)c; return wifi_access(W_SMMU, o, v, 0, 1);}
static int wifi_smmu_write64(void *c, size_t o, uint64_t v) {(void)c; return wifi_access(W_SMMU, o, &v, 1, 1);}
static int wifi_smmu_barrier(void *c) {(void)c; __asm__ volatile("dsb sy" ::: "memory"); return wifi_fault ? EIO : 0;}

/* pudding_wifi.c:859-877 (the page tables only; the arena below). */
static vm_offset_t
wifi_contig(size_t bytes, uint64_t *pa, kma_flags_t extra)
{
	vm_offset_t va = 0;
	if (kmem_alloc_contig(kernel_map, &va, bytes, PAGE_MASK, 0, 0, KMA_DATA | KMA_ZERO | extra,
	    VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) return 0;
	*pa = ptoa_64(pmap_find_phys(kernel_pmap, va));
	return va;
}

#define WIFI_ARENA_PNUM_MASK 0x1ffu   /* kmem_alloc_contig pnum_mask: first page 2 MiB-aligned physically (mask is VA only) */

static unsigned
wifi_dma_mib(unsigned mib)
{
	if (mib < WUJI_WIFI_DMA_MIB_MIN) mib = WUJI_WIFI_DMA_MIB_MIN;
	if (mib > WUJI_WIFI_DMA_MIB_MAX) mib = WUJI_WIFI_DMA_MIB_MAX;
	return mib;
}

/* The pageout state around the arena's allocation (b6 critic: decides launch settling versus the GC thread). Pages of 4 KiB. */
static void
wifi_vm_log(const char *when)
{
	WUJI_LOG("wuji wifi: vm %s: free %u target %u min %u reserved %u speculative %u active %u inactive %u wire %u compressor %u "
	    "purgeable %llu\n", when, vm_page_free_count, vm_page_free_target, vm_page_free_min, vm_page_free_reserved,
	    vm_page_speculative_count, vm_page_active_count, vm_page_inactive_count, vm_page_wire_count, vm_compressor_pool_size(),
	    counter_load(&vm_page_purgeable_count));
}

static uint64_t
wifi_ms_since(uint64_t t0)
{
	uint64_t ns;
	absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
	return ns / 1000000;
}

/* The arena's physically contiguous runs, in VA (= IOVA) order; ranges NULL only counts. 0: a page without a translation. */
static unsigned
wifi_arena_runs(struct wifi_dma_state *d, ArmSmmu4KRange *ranges)
{
	unsigned n = 0;
	uint64_t prev = 0;
	for (size_t off = 0; off < d->bytes; off += PAGE_SIZE) {
		ppnum_t page = pmap_find_phys(kernel_pmap, (addr64_t)(d->arena + off));
		if (!page) return 0;
		uint64_t pa = ptoa_64(page);
		if (!off || pa != prev + PAGE_SIZE) {
			if (ranges) ranges[n] = (ArmSmmu4KRange){WUJI_WIFI_IOVA + off, pa, 0, ArmSmmu4KRead | ArmSmmu4KWrite, 0, 2};
			n++;
		}
		if (ranges) ranges[n - 1].bytes += PAGE_SIZE;
		prev = pa;
	}
	return n;
}

/* Wired, zeroed pages; one contiguous try when they come in more than WIFI_RANGES_MAX runs. Not freed once mapped. d->contig is set
 * by whoever allocated the arena (wuji_wifi_reserve_early, or the contiguous try below). */
static int
wifi_arena_alloc(struct wifi_dma_state *d, ArmSmmu4KRange **out)
{
	/* Normally reserved already (early, or the waiting try before the lock). Here only after that failed, under the apps-SMMU
	 * lock: no page wait while touch and audio may wait on the lock. */
	if (!d->arena &&
	    kmem_alloc(kernel_map, &d->arena, d->bytes, KMA_DATA | KMA_ZERO | KMA_NOPAGEWAIT, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS)
		d->arena = 0;
	unsigned n = d->arena ? wifi_arena_runs(d, NULL) : 0;
	if (d->arena && (!n || n > WIFI_RANGES_MAX)) {
		WUJI_LOG("wuji wifi: wired arena in %u runs: one contiguous %#zx instead\n", n, d->bytes);
		kmem_free(kernel_map, d->arena, d->bytes);
		d->arena = 0;
		d->early = 0;
	}
	if (!d->arena) {
		uint64_t pa;
		d->arena = wifi_contig(d->bytes, &pa, KMA_NONE);
		d->contig = 1;
		n = d->arena ? wifi_arena_runs(d, NULL) : 0;
	}
	if (!d->arena || !n) return ENOMEM;
	*out = IOMallocData(n * sizeof(**out));
	if (!*out) return ENOMEM;
	d->ranges = n;   /* the array's size, also for its free */
	return wifi_arena_runs(d, *out) == n ? 0 : EIO;
}

/* Normal non-cacheable (VM_WIMG_WCOMB) CPU mappings, and the zeroing's dirty lines cleaned out first: wuji has no hardware
 * coherence for this endpoint although the DT says dma-coherent (GPU finding), so the SMMU attributes are NC as well. */
static void
wifi_nocache(const ArmSmmu4KRange *ranges, unsigned n)
{
	for (unsigned i = 0; i < n; i++) {
		for (uint64_t off = 0; off < ranges[i].bytes; off += PAGE_SIZE)
			pmap_set_cache_attributes((ppnum_t)atop_64(ranges[i].physical + off), VM_WIMG_WCOMB);
		flush_dcache64((addr64_t)ranges[i].physical, (unsigned)ranges[i].bytes, TRUE);
	}
	__asm__ volatile("dsb sy" ::: "memory");
}

/* pudding_wifi.c:878-975 wifi_dma_locked: a free exact stream slot and a disabled bank no valid S2CR references, scanned down from
 * banks - 2 (bank 0 and banks in use skipped; wuji's firmware banks are 0-5, the touch GPI reuses 3), own 4K tables for
 * [WUJI_WIFI_IOVA, +bytes), SID 0x1401 attached. Endpoint bus mastering is off throughout. */
static int
wifi_dma_setup_locked(struct wifi_dma_state *d)
{
	uint32_t id0, id1, id2;
	WIFI_STEP("own SMMU context for SID 0x1401");
	WIFI_TRY(wifi_rd(W_SMMU, 0x20, &id0));
	WIFI_TRY(wifi_rd(W_SMMU, 0x24, &id1));
	WIFI_TRY(wifi_rd(W_SMMU, 0x28, &id2));
	unsigned slots = id0 & 255, banks = id1 & 255, s2banks = (id1 >> 16) & 255;
	uint64_t page = id1 & (1u << 31) ? 0x10000 : 0x1000;
	uint64_t cbbase = page << (((id1 >> 28) & 7) + 1);
	if (!(id0 & 1u << 27) || !slots || slots > 128 || !banks || banks > 128 || s2banks >= banks ||
	    cbbase + banks * page > wifi_windows[W_SMMU].bytes || id0 & 1u << 8) return ENOTSUP;
	uint64_t used[2] = {0, 0}, asid_used[4] = {0, 0, 0, 0};   /* bitmaps: 16 KiB kernel stacks */
	d->slot = ~0u;
	for (unsigned s = 0; s < slots; s++) {
		uint32_t smr, route;
		WIFI_TRY(wifi_rd(W_SMMU, 0x800 + s * 4, &smr));
		WIFI_TRY(wifi_rd(W_SMMU, 0xc00 + s * 4, &route));
		if (!(smr & 1u << 31)) {if (d->slot == ~0u) d->slot = s; continue;}
		if (((0x1401u ^ smr) & ~(smr >> 16) & 0x7fff) == 0) return EBUSY;
		if (((route >> 16) & 3) == 0 && (route & 255) < banks) used[(route & 255) / 64] |= 1ull << ((route & 255) % 64);
	}
	for (unsigned b = s2banks; b < banks; b++) {
		if (!(used[b / 64] & 1ull << (b % 64))) continue;
		uint32_t ctl;
		WIFI_TRY(wifi_rd(W_SMMU, cbbase + b * page, &ctl));
		if (ctl & 1) {
			uint64_t ttbr;
			WIFI_TRY(wifi_access(W_SMMU, cbbase + b * page + 0x20, &ttbr, 0, 1));
			if ((ttbr >> 48) < 256) asid_used[(ttbr >> 48) / 64] |= 1ull << ((ttbr >> 48) % 64);
		}
	}
	d->bank = ~0u;
	if (banks > s2banks + 1u) {
		for (unsigned b = banks - 1u; b-- > s2banks;) {
			if (b == 0u || used[b / 64] & 1ull << (b % 64)) continue;
			uint32_t ctl;
			WIFI_TRY(wifi_rd(W_SMMU, cbbase + b * page, &ctl));
			if (!(ctl & 1)) {d->bank = b; break;}
		}
	}
	unsigned asid = 1;
	while (asid < 256 && asid_used[asid / 64] & 1ull << (asid % 64)) asid++;
	if (d->slot == ~0u || d->bank == ~0u || asid == 256) return EBUSY;
	d->gr1 = page;
	WUJI_LOG("wuji wifi: SMMU %u slots %u banks: SID 0x1401 -> slot %u, bank %u (at %#llx), ASID %u\n", slots, banks, d->slot, d->bank,
	    cbbase + d->bank * page, asid);
	d->io = (ArmSmmu4KIo){NULL, wifi_windows[W_SMMU].bytes, wifi_smmu_read32, wifi_smmu_read64, wifi_smmu_write32, wifi_smmu_write64,
	    wifi_smmu_barrier};
	WIFI_TRY(wifi_wr(W_SMMU, 0xc00 + d->slot * 4, 2u << 16));   /* the free slot's S2CR faults before anything is attached */
	ArmSmmu4KStream route = {d->slot, 0x1401};
	if (ArmSmmu4KCheckFaultedStreams(&d->io, &route, 1, d->bank, &d->sres) != ArmSmmu4KSuccess) return EBUSY;
	if (!d->tables) d->tables = wifi_contig(WIFI_TABLE_BYTES, &d->tables_pa, KMA_PERMANENT);   /* else reserved early */
	if (!d->tables) return ENOMEM;
	ArmSmmu4KRange *ranges = NULL;
	int err = wifi_arena_alloc(d, &ranges);
	static const uint8_t widths[6] WIFI_CONST = {32, 36, 40, 42, 44, 48};
	unsigned encoding = (id2 >> 4) & 15;
	if (!err && (encoding >= sizeof(widths) || (d->tables_pa + WIFI_TABLE_BYTES) >> widths[encoding])) err = ENOTSUP;
	for (unsigned i = 0; !err && i < d->ranges; i++)
		if ((ranges[i].physical + ranges[i].bytes) >> widths[encoding]) err = ENOTSUP;
	if (!err) {
		d->tcfg = (ArmSmmu4KConfig){32, widths[encoding], d->tables_pa, (WIFI_DMA_LIMIT - WUJI_WIFI_IOVA) / 0x1000};
		uint64_t t0 = mach_absolute_time();
		ArmSmmu4KStatus built = ArmSmmu4KBuild(&d->tcfg, ranges, d->ranges, (uint64_t *)d->tables, WIFI_TABLE_BYTES / 0x1000, &d->tres);
		uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
		WUJI_LOG("wuji wifi: SMMU tables for %u ranges built in %llu ms\n", d->ranges, ns / 1000000);
		if (built != ArmSmmu4KSuccess) {
			WUJI_LOG("wuji wifi: SMMU tables for %u ranges: status %d\n", d->ranges, built);
			err = ENOTSUP;
		}
	}
	if (err) {   /* nothing points at the arena yet: give it back (its cache attributes are still the default) */
		if (ranges) IOFreeData(ranges, d->ranges * sizeof(*ranges));
		if (d->arena) kmem_free(kernel_map, d->arena, d->bytes);
		d->arena = 0;
		return err;
	}
	wifi_nocache(ranges, d->ranges);
	WUJI_LOG("wuji wifi: DMA arena %#zx bytes in %u physical runs (contiguous allocation %u, early %u), first at pa %#llx; "
	    "%zu table pages\n", d->bytes, d->ranges, d->contig, d->early, ranges[0].physical, d->tres.table_pages);
	IOFreeData(ranges, d->ranges * sizeof(*ranges));
	clean_dcache64(d->tables_pa, WIFI_TABLE_BYTES, TRUE);
	d->ctx = (ArmSmmu4KContextConfig){&d->tcfg, NULL, &d->tres, NULL, id0, id2, asid, 0, 0, 0, 0};
	/* No qcom,actlr entry of wuji's apps_smmu matches SID 0x1401 (as pudding's). */
	WIFI_TRY(wifi_wr(W_SMMU, cbbase + d->bank * page + 4, 0));
	uint32_t actlr;
	WIFI_TRY(wifi_rd(W_SMMU, cbbase + d->bank * page + 4, &actlr));
	if (actlr) return EIO;
	ArmSmmu4KProgramResult result;
	if (ArmSmmu4KProgramDisabledContext(&d->io, d->bank, &d->ctx, 1000, &result) != ArmSmmu4KSuccess) return EIO;
	if (ArmSmmu4KAttachStreams(&d->io, &d->stream, &route, 1, d->bank, &d->ctx, &d->sres) != ArmSmmu4KSuccess) return EIO;
	d->context_offset = cbbase + d->bank * page;
	/* Bounded FSR polling from here, CFIE clear: there is no interrupt handler for this bank. */
	WIFI_TRY(wifi_rd(W_SMMU, d->context_offset, &d->context_control));
	d->context_control &= ~(1u << 6);
	WIFI_TRY(wifi_wr(W_SMMU, d->context_offset, d->context_control));
	uint32_t control;
	WIFI_TRY(wifi_rd(W_SMMU, d->context_offset, &control));
	if (control != d->context_control) return EIO;
	wuji_wifi_stats[6] = (int32_t)d->bank;
	WUJI_LOG("wuji wifi: SID 0x1401 -> bank %u slot %u ASID %u, IOVA %#llx/%#zx\n", d->bank, d->slot, asid, WUJI_WIFI_IOVA, d->bytes);
	wifi_phase = 4;
	return 0;
}

/* The slot pick through the route (ArmSmmu4KAttachStreams sets the SMR valid) under the apps-SMMU lock, as sheng's Sm8550AppsSmmu.h
 * asks of its callers: touch (TouchProbe.cpp smmuStreams) and audio (WujiAudio.cpp smmuStreams) pick free SMRs too. */
static int
wifi_dma_setup(struct wifi_dma_state *d)
{
	/* apfs-121 (start 94 s): the NOPAGEWAIT try and the contiguous fallback both failed (ENOMEM), and it never got an arena.
	 * apfs-122: 16 NOPAGEWAIT retries 2 s apart, arena at 127 s. A no-wait 96 MiB try needs 24.7k free pages while the 4K pageout
	 * daemon only keeps ~2000 (VM_PAGE_FREE_TARGET_LIMIT), so it is a gamble on timing (b6). Normally wuji_wifi_reserve_early took
	 * the arena at 36.6 s; else one try here that may wait for pages (the pageout daemon reclaims them, as for any large wired
	 * kernel allocation), outside the apps-SMMU lock so touch and audio never wait on this. */
	static const char vm_kept[] WIFI_CONST = "at DMA setup (early arena)";
	static const char vm_late[] WIFI_CONST = "before the late arena try";
	wifi_vm_log(d->arena ? vm_kept : vm_late);
	if (!d->arena) {
		uint64_t t0 = mach_absolute_time();
		if (kmem_alloc(kernel_map, &d->arena, d->bytes, KMA_DATA | KMA_ZERO, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) d->arena = 0;
		WUJI_LOG("wuji wifi: late wired arena %#zx (page wait allowed): allocated %u in %llu ms\n", d->bytes, d->arena != 0,
		    wifi_ms_since(t0));
	}
	if (!sm8850_apps_smmu_lock()) {
		if (d->arena) kmem_free(kernel_map, d->arena, d->bytes);
		d->arena = 0;
		return ENOMEM;
	}
	d->ranges = 0;   /* set by wifi_arena_alloc: an error before it leaves the reserved arena unused, so it goes back */
	int err = wifi_dma_setup_locked(d);
	sm8850_apps_smmu_unlock();
	if (err && d->arena && !d->ranges) {
		kmem_free(kernel_map, d->arena, d->bytes);
		d->arena = 0;
	}
	return err;
}

/* pudding_wifi.c:977-1000 wifi_dma_health: the owned context still faults nothing and is still ours. */
static int
wifi_dma_health(void)
{
	struct wifi_dma_state *d = wifi_dmas;
	if (!d || !d->context_offset) return wifi_fault ? EIO : 0;
	uint64_t now = wifi_now(NULL);
	if (now < d->check_at) return wifi_fault ? EIO : 0;
	d->check_at = now + 1000;
	uint32_t fsr, control, smr, s2cr;
	WIFI_TRY(wifi_rd(W_SMMU, d->context_offset + 0x58, &fsr));
	WIFI_TRY(wifi_rd(W_SMMU, d->context_offset, &control));
	WIFI_TRY(wifi_rd(W_SMMU, 0x800 + d->slot * 4, &smr));
	WIFI_TRY(wifi_rd(W_SMMU, 0xc00 + d->slot * 4, &s2cr));
	if ((fsr & 0xc00001feu) || control != d->context_control || smr != 0x80001401u || s2cr != d->bank) {
		uint64_t far = 0;
		if (fsr & 0xc00001feu) (void)wifi_access(W_SMMU, d->context_offset + 0x60, &far, 0, 1);
		WUJI_LOG("wuji wifi: own DMA fault/change FSR %#x FAR %#llx SCTLR %#x SMR %#x S2CR %#x\n", fsr, far, control, smr, s2cr);
		wifi_fault = 1;
		return EIO;
	}
	return 0;
}

/* ---- the C API (WujiWifi.h) ---- */
static int
wifi_milestone1(void)
{
	WIFI_TRY(wifi_survey());
	wifi_phase = 0;
	if (wifi_flags & WUJI_F_WIFI_SURVEY) {WUJI_LOG("wuji wifi: survey only (wuji-f 0x10000)\n"); return ECANCELED;}
	WIFI_TRY(wifi_power());
	WIFI_TRY(wifi_pcie_resources());
	WIFI_TRY(wifi_pcie_link());
	WIFI_TRY(wifi_mhi_peek());
	WUJI_LOG("wuji wifi: milestone 1 PASS: WCN7860 %#x on PCIe0, BAR0 %#x\n", (uint32_t)wuji_wifi_stats[2], 0x40400000u);
	return 0;
}

uint32_t
wuji_wifi_board_flags(void)
{
	static int read;
	if (!read) {
		static const char f_arg[] WIFI_CONST = "wuji-f";
		uint32_t f = 0;
		PE_parse_boot_argn(f_arg, &f, sizeof(f));
		wifi_flags = f;
		read = 1;
	}
	return wifi_flags;
}

int
wuji_wifi_board_link(void)
{
	(void)wuji_wifi_board_flags();
	WIFI_STEP("start");
	return wifi_milestone1();
}

int
wuji_wifi_board_endpoint(struct wuji_wifi_ep *ep)
{
	if (wifi_phase < 3 || wifi_fault || !wifi_va[W_BAR] || !wifi_va[W_CFG] || !wifi_va[W_DBI]) return ENODEV;
	if (!wifi_msi_cap || !wifi_pcie_cap) return ENOTSUP;   /* sheng findCaps: both */
	ep->bar = (volatile void *)wifi_va[W_BAR];
	ep->bar_len = wifi_windows[W_BAR].bytes;
	ep->cfg = (volatile uint32_t *)wifi_va[W_CFG];
	ep->dbi = (volatile uint32_t *)wifi_va[W_DBI];
	ep->parf = (volatile uint32_t *)wifi_va[W_PARF];
	ep->device_id = (uint16_t)((uint32_t)wuji_wifi_stats[2] >> 16);
	ep->msi_cap = (uint16_t)wifi_msi_cap;
	ep->pcie_cap = (uint16_t)wifi_pcie_cap;
	return 0;
}

int
wuji_wifi_board_dma(unsigned mib, struct wuji_wifi_arena *arena)
{
	if (wifi_phase < 3 || wifi_fault) return ENODEV;
	if (wifi_dmas) return EBUSY;
	const size_t bytes = (size_t)wifi_dma_mib(mib) << 20;
	/* the early arena and tables (wuji_wifi_reserve_early), if any; taken once, so wuji_wifi_board_done never frees them */
	struct wifi_dma_state *d = __atomic_exchange_n(&wifi_early, NULL, __ATOMIC_ACQ_REL);
	if (d && d->arena && d->bytes != bytes) {   /* the same wifi-dma-mib parse, so not expected: keep only the tables */
		WUJI_LOG("wuji wifi: early arena %#zx is not the %#zx asked for: released\n", d->bytes, bytes);
		kmem_free(kernel_map, d->arena, d->bytes);
		d->arena = 0;
		d->contig = d->early = 0;
	}
	if (!d) d = IOMallocZeroData(sizeof(*d));
	if (!d) return ENOMEM;
	d->bytes = bytes;
	/* Everything handed to the endpoint stays mapped and allocated for the rest of the boot, also on failure (pudding's rule:
	 * nothing is freed while the endpoint might still master the bus): d is never freed. */
	wifi_dmas = d;
	int err = wifi_dma_setup(d);
	if (err) {
		wifi_dmas = NULL;
		return err;
	}
	arena->va = (uint8_t *)d->arena;
	arena->iova = WUJI_WIFI_IOVA;
	arena->bytes = d->bytes;
	arena->bank = d->bank;
	arena->slot = d->slot;
	arena->ranges = d->ranges;
	return 0;
}

int
wuji_wifi_board_master(int on)
{
	uint32_t value, check;
	WIFI_STEP("endpoint bus master");
	if (on && (!wifi_dmas || !wifi_dmas->context_offset)) return EPERM;   /* never before the own context is attached */
	WIFI_TRY(wifi_rd(W_CFG, 4, &value));
	value = (value & 0xfffbu) | 2u | (on ? 4u : 0u);
	WIFI_TRY(wifi_wr(W_CFG, 4, value));
	WIFI_TRY(wifi_rd(W_CFG, 4, &check));
	if ((check & 0x406u) != (value & 0x406u)) return EIO;
	if (on) wifi_phase = 5;
	WUJI_LOG("wuji wifi: endpoint command %#x (bus master %u)\n", check & 0xffffu, on ? 1u : 0u);
	return 0;
}

/* sheng WifiProbe.cpp pCfgRead/pCfgWrite on wifi_access (32-bit window accesses, the fault latch): bit 31 = relative to the PCI
 * Express capability, sizes 1/2/4 at natural alignment inside the 4 KiB configuration space. */
static int
wifi_cfg_offset(int off, int size, uint32_t *at)
{
	uint32_t o = (uint32_t)off;
	if (o & 0x80000000u) {
		if (!wifi_pcie_cap) return EINVAL;
		o = wifi_pcie_cap + (o & 0x7fffffffu);
	}
	if ((size != 1 && size != 2 && size != 4) || (o & (uint32_t)(size - 1)) || o > 0x1000u - (uint32_t)size) return EINVAL;
	*at = o;
	return 0;
}

int
wuji_wifi_board_cfg_read(int off, int size, uint32_t *v)
{
	uint32_t o, w = ~0u;
	*v = ~0u;
	WIFI_TRY(wifi_cfg_offset(off, size, &o));
	WIFI_TRY(wifi_rd(W_CFG, o & ~3u, &w));
	*v = size == 4 ? w : size == 2 ? (w >> ((o & 2) * 8)) & 0xffffu : (w >> ((o & 3) * 8)) & 0xffu;
	return 0;
}

int
wuji_wifi_board_cfg_write(int off, int size, uint32_t v)
{
	uint32_t o, w;
	WIFI_TRY(wifi_cfg_offset(off, size, &o));
	if (size == 4) return wifi_wr(W_CFG, o, v);
	unsigned shift = (o & (size == 2 ? 2u : 3u)) * 8;
	uint32_t mask = (size == 2 ? 0xffffu : 0xffu) << shift;
	WIFI_TRY(wifi_rd(W_CFG, o & ~3u, &w));
	return wifi_wr(W_CFG, o & ~3u, (w & ~mask) | ((v << shift) & mask));
}

/* Ath12kWifi reads and writes BAR0 directly (nw_board->bar), past wifi_bar_gate: the probe runs this from its poll, rate-limited.
 * Own context still clean, link up, and when the endpoint answers but its core reset cleared BAR0 or the command register, they
 * are written back (sheng WifiProbe.cpp:538-546 linkRecover); then the whole gate. A failure here latches wifi_fault. */
int
wuji_wifi_board_health(void)
{
	uint32_t ltssm, elbi, link, id, cmd, bar0, bar1;
	if (wifi_fault) return EIO;
	WIFI_TRY(wifi_dma_health());
	WIFI_TRY(wifi_link_ok(&ltssm, &elbi, &link, 500));
	WIFI_TRY(wifi_rd(W_CFG, 0, &id));
	WIFI_TRY(wifi_rd(W_CFG, 4, &cmd));
	WIFI_TRY(wifi_rd(W_CFG, 0x10, &bar0));
	WIFI_TRY(wifi_rd(W_CFG, 0x14, &bar1));
	uint32_t want = wifi_phase >= 5 ? 6u : 2u;
	if (id == 0x110e17cbu && cmd != ~0u && ((bar0 & ~15u) != 0x40400000u || bar1 || (cmd & 6u) != want)) {
		WIFI_TRY(wifi_wr(W_CFG, 0x10, 0x40400000u | (bar0 & 15u)));
		WIFI_TRY(wifi_wr(W_CFG, 0x14, 0));
		WIFI_TRY(wifi_wr(W_CFG, 4, (cmd & 0xfff8u) | want));
		if (++wifi_restored <= 4 || !(wifi_restored & 63))
			WUJI_LOG("wuji wifi: endpoint BAR0 %#x/%#x command %#x after a reset: restored (%u)\n", bar0, bar1, cmd, wifi_restored);
	}
	return wifi_bar_gate();
}

int
wuji_wifi_board_fault(uint32_t out[10])
{
	struct wifi_dma_state *d = wifi_dmas;
	if (!d || !d->context_offset || !wifi_va[W_SMMU]) return 0;
	/* Raw reads: this also runs after the fault latch has closed wifi_access. */
	volatile uint32_t *g = (volatile uint32_t *)wifi_va[W_SMMU];
	volatile uint32_t *cb = (volatile uint32_t *)(wifi_va[W_SMMU] + d->context_offset);
	out[0] = g[0x48 / 4]; out[1] = g[0x50 / 4];
	out[2] = cb[0x58 / 4]; out[3] = cb[0x60 / 4]; out[4] = cb[0x64 / 4]; out[5] = cb[0x68 / 4];
	out[6] = cb[0]; out[7] = cb[0x30 / 4]; out[8] = cb[0x20 / 4]; out[9] = g[(d->gr1 + 4 * d->bank) / 4];
	return 1;
}

/* Before launchd (load_init_program at 37.4 s) and the cs-4k pass, ~900k pages free: the 1 GiB GPU pool took 295 ms here through
 * the same kmem_alloc_contig. 2 MiB-aligned physically (pnum_mask), as sheng's window; no max_pnum (all of XNU's RAM is at
 * pa >= 0x8_0000_0000, apfs-122 low-page requests failed) and no NOPAGEWAIT. Fallback: wired pages, page wait allowed. The SMMU
 * table pages too. Only memory: the slot, bank, cache attributes (wifi_nocache) and bus mastering stay with wuji_wifi_board_dma. */
void
wuji_wifi_reserve_early(void)
{
	const uint32_t f = wuji_wifi_board_flags();
	if (!(f & WUJI_F_WIFI) || !(f & WUJI_F_WIFI_STACK) || (f & WUJI_F_WIFI_SURVEY) || __atomic_load_n(&wifi_early, __ATOMIC_ACQUIRE) ||
	    wifi_dmas) return;
	static const char mib_arg[] WIFI_CONST = "wifi-dma-mib";
	static const char vm_early[] WIFI_CONST = "before the early arena";
	uint32_t mib = WUJI_WIFI_DMA_MIB;   /* as WujiWifiProbe.cpp parses it for wuji_wifi_board_dma */
	PE_parse_boot_argn(mib_arg, &mib, sizeof(mib));
	struct wifi_dma_state *d = IOMallocZeroData(sizeof(*d));
	if (!d) return;
	d->bytes = (size_t)wifi_dma_mib(mib) << 20;
	wifi_vm_log(vm_early);
	uint64_t t0 = mach_absolute_time();
	if (kmem_alloc_contig(kernel_map, &d->arena, d->bytes, PAGE_MASK, 0, WIFI_ARENA_PNUM_MASK, KMA_DATA | KMA_ZERO,
	    VM_KERN_MEMORY_IOKIT) == KERN_SUCCESS)
		d->contig = 1;
	else if (kmem_alloc(kernel_map, &d->arena, d->bytes, KMA_DATA | KMA_ZERO, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS)
		d->arena = 0;
	const uint64_t arena_ms = wifi_ms_since(t0);
	d->early = d->arena != 0;
	d->tables = wifi_contig(WIFI_TABLE_BYTES, &d->tables_pa, KMA_PERMANENT);
	const unsigned runs = d->arena ? wifi_arena_runs(d, NULL) : 0;
	const uint64_t pa = d->arena ? ptoa_64(pmap_find_phys(kernel_pmap, (addr64_t)d->arena)) : 0;
	WUJI_LOG("wuji wifi: early DMA arena %#zx: allocated %u (contiguous %u) in %llu ms, %u physical runs, first pa %#llx "
	    "(2 MiB aligned %u); tables %#x at pa %#llx\n", d->bytes, d->early, d->contig, arena_ms, runs, pa,
	    pa && !(pa & 0x1fffffull), WIFI_TABLE_BYTES, d->tables ? d->tables_pa : 0);
	if (!d->arena && !d->tables) {IOFreeData(d, sizeof(*d)); return;}
	__atomic_store_n(&wifi_early, d, __ATOMIC_RELEASE);   /* taken by the Wi-Fi thread (wujiFeatureThread, ~57 s later) */
}

void
wuji_wifi_board_done(int err)
{
	/* An error before wuji_wifi_board_dma took the early arena: nothing maps it, give the 96 MiB back (the KMA_PERMANENT table
	 * pages stay). After that wifi_early is NULL, so a later stop (the health check) never frees a mapped arena. */
	struct wifi_dma_state *e = err ? __atomic_exchange_n(&wifi_early, NULL, __ATOMIC_ACQ_REL) : NULL;
	if (e) {
		if (e->arena) {
			WUJI_LOG("wuji wifi: early DMA arena %#zx released (stopped before the SMMU mapping)\n", e->bytes);
			kmem_free(kernel_map, e->arena, e->bytes);
		}
		IOFreeData(e, sizeof(*e));
	}
	wuji_wifi_stats[1] = err;
	wuji_wifi_stats[0] = err ? -(int32_t)wifi_phase - 1 : (int32_t)wifi_phase;
	if (err && wifi_step) WUJI_LOG("wuji wifi: stopped in %s (phase %u): %d\n", wifi_step, wifi_phase, err);
	else if (err) WUJI_LOG("wuji wifi: stopped before the board started (phase %u): %d\n", wifi_phase, err);
}
