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
 *   0x20000    (with 0x2) milestone 2 draft: an own apps SMMU context for SID 0x1401 (pudding wifi_dma_locked with the ArmSmmu4K
 *              kit already in package/adreno), the firmware /private/var/ngpu/firmware/qcom/peach/amss20.bin staged into it
 *              (WujiWifiMhiFirmware.c = pudding's PeachMhiFirmware.c), polled MSI, the BHI SBL download, and the execution
 *              environment watched for SBL (1). The MHI host, QRTR/WLFW, BHIe AMSS and the network are not here yet.
 * Log lines start with "wuji wifi:"; before each new register region "wuji wifi: next: first access to <name> at <pa>" and a 1.2 s
 * pause, so the line reaches the USB console before the access (a hang there means that region: the Gunyah watchdog resets 30 s
 * later with no further log). The USB live log drops lines under load: read the console capture before calling something a hang.
 * Every BAR0 access first passes wifi_bar_gate(): link up (ELBI XMLH_LINK_UP, LNKSTA DLLLA, PARF LTSSM still L0) and the
 * endpoint's Memory Space Enable, and once (logged) BAR0/BAR1, PMCSR D0, iATU region 2 and the root port's memory decode.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/errno.h>
#include <sys/proc.h>
#include <sys/vnode.h>
#include <sys/fcntl.h>
#include <sys/uio.h>
#include <sys/kauth.h>
#include <sys/random.h>
#include <mach/mach_time.h>
#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <vm/pmap.h>
#include <vm/vm_kern.h>
#include <vm/vm_kern_xnu.h>     /* xnu-12377 declares kmem_alloc_contig and KMA_* here (as WujiSoccpStart.c) */
#include <arm/caches_internal.h>
#include "WujiLog.h"
#include "WujiWifiPcieData.h"
#include "WujiWifiMhiFirmware.h"
#include "adreno/ArmSmmu4KStreams.h"

#define WUJI_F_WIFI          0x2u
#define WUJI_F_WIFI_SURVEY   0x10000u    /* USB moved to 0x1000-0x4000 (WujiUsb.h) */
#define WUJI_F_WIFI_FW       0x20000u

extern kern_return_t thread_terminate(thread_t);
extern ppnum_t pmap_find_phys(pmap_t, addr64_t);
extern void pmap_set_cache_attributes(ppnum_t, unsigned int);
extern vm_offset_t ml_io_map_unmappable(vm_offset_t, vm_size_t, unsigned int);
extern volatile int native_gpu_addon_stage;            /* kern_exec.c: the addon's files are on the Data volume */
extern volatile int32_t wuji_touch_stats[8];           /* TouchProbe.cpp: [0] 1..3 while its thread runs, 4 or <0 when done */
/* The ArmSmmu4K kit (package/adreno) comes with the GPU objects, or is compiled for this file when the build has no GPU firmware. */

void wuji_wifi_start(void);
volatile int32_t wuji_wifi_stats[8];   /* [0] phase (negative: failed in it), [1] error, [2] cfg id, [3] gen<<8|width, [4] EE,
                                          [5] BHI status, [6] SMMU bank, [7] MHISTATUS */

#define WIFI_CONST __attribute__((section("__DATA_CONST,__const")))
#define WIFI_TRY(expr) do { int err_ = (expr); if (err_) return err_; } while (0)
/* The step name lives in __DATA_CONST, as WUJI_LOG's formats. */
#define WIFI_STEP(s) do { static const char step_[] WIFI_CONST = s; wifi_step = step_; } while (0)

/* ---- windows (pudding_wifi.c:408-419, wuji DT addresses; RSC and cmd-db as TouchProbe.cpp kRsc/kCmdDb) ---- */
enum { W_GCC, W_PARF, W_PHY, W_SM, W_CRM, W_COMMON, W_DBI, W_ATU, W_CFG, W_BAR, W_SMMU, W_EN, W_SW, W_PERST, W_SOL,
       W_RSC, W_DB, W_NWIN };
struct wifi_window { uint64_t pa; uint32_t bytes; char name[20]; };
static const struct wifi_window wifi_windows[W_NWIN] WIFI_CONST = {
    {0x00100000, 0xb0000, "GCC"},           {0x01c00000, 0x3000, "PCIe0 PARF"},
    {0x01c06000, 0x2000, "PCIe0 PHY"},      {0x01d07000, 0x7000, "PCIe0 state manager"},
    {0x01d01000, 0x2000, "PCIe CRM"},       {WUJI_WIFI_CRM_COMMON_PA, WUJI_WIFI_CRM_COMMON_BYTES, "PCIe CRM common"},
    {0x400000000, 0x10000, "PCIe0 DBI"},    {0x410000000, 0x1000, "PCIe0 iATU"},
    {0x400100000, 0x4000, "PCIe0 bus 1 cfg"}, {0x40400000, 0x200000, "Peach BAR0"},
    {0x15000000, 0x100000, "apps SMMU"},    {0x0f110000, 0x1000, "TLMM 16 WLAN_EN"},
    {0x0f112000, 0x2000, "TLMM 18-19 SW_CTRL"}, {0x0f166000, 0x3000, "TLMM 102-104 PCIe0"},
    {0x0f1cc000, 0x2000, "TLMM 204-205 SOL"}, {0x18920000, 0x10000, "apps RSC DRV2"},
    {0x81c60000, 0x20000, "cmd-db"},
};
static vm_offset_t wifi_va[W_NWIN];
static int wifi_fault;
static unsigned wifi_phase, wifi_msi_cap, wifi_pm_cap;
static unsigned wifi_ltssm_up = ~0u, wifi_bar_checked;   /* PARF LTSSM state read at link-up; BAR0 decode path checked once */
static const char *wifi_step;
static uint32_t wifi_flags;
struct wifi_dma_state;
static struct wifi_dma_state *wifi_dmas;   /* milestone 2 only; heap, lives for the boot */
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

/* Mapped on first use, with its name logged first and 1.2 s for the USB console to send it (TouchProbe.cpp next()); mapping alone
 * touches nothing. Device-nGnRnE (VM_WIMG_IO); the mapping is checked to translate to the window's own pa (AT, no device access). */
static int
wifi_map(unsigned index)
{
	if (wifi_va[index]) return 0;
	const struct wifi_window *w = &wifi_windows[index];
	WUJI_LOG("wuji wifi: next: first access to %s at %#llx (%s)\n", w->name, w->pa, wifi_step);
	IOSleep(1200);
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

/* ---- RPMh VRM/ARC votes through apps RSC DRV2 (pudding_wifi.c:121-296; WujiSoccpStart.c rpmh_write1 is the same code) ----
 * One TCS per command. TouchProbe.cpp's L4B_E0 vote uses the same DRV with no shared lock: wifi_thread waits for it to finish. */
static LCK_GRP_DECLARE(wifi_grp, "wuji-wifi");
static LCK_MTX_DECLARE(wifi_rpmh_mtx, &wifi_grp);
static int wifi_rpmh_state;   /* 0 unchecked, 1 ok, -1 failed */
#define PW_CMDDB_SIZE  0x20000u
#define PW_TCS_OFF     0xd00u
#define PW_TCS_STRIDE  0x2a0u
#define PW_ACTIVE_N    3u

static uint32_t pw_rd(unsigned w, uint32_t off) {uint32_t v = 0; (void)wifi_rd(w, off, &v); return v;}
static void pw_wr(unsigned w, uint32_t off, uint32_t v) {(void)wifi_wr(w, off, v);}
static uint16_t pw_db16(uint32_t off) {return (uint16_t)(pw_rd(W_DB, off & ~3u) >> (8u * (off & 3u)));}

static int
pw_rpmh_init_locked(void)
{
	if (wifi_rpmh_state) return wifi_rpmh_state > 0 ? 0 : ENODEV;
	uint32_t magic = 0, id = 0;
	if (wifi_rd(W_DB, 4, &magic) || wifi_rd(W_RSC, 0, &id)) {wifi_rpmh_state = -1; return EIO;}
	if (magic != 0x0c0330dbu || ((id >> 16) & 0xffu) < 3u) {
		WUJI_LOG("wuji wifi: RPMh mismatch: RSC id %#x cmd-db magic %#x\n", id, magic);
		wifi_rpmh_state = -1;
		return ENODEV;
	}
	wifi_rpmh_state = 1;
	return 0;
}

static int
pw_cmddb_find(const char *res, uint32_t *addr, uint32_t *aux, uint32_t *auxlen, unsigned *slave_out)
{
	uint32_t key[2] = {0, 0};
	for (unsigned i = 0; i < 8u && res[i]; i++) key[i / 4u] |= (uint32_t)(uint8_t)res[i] << (8u * (i % 4u));
	for (unsigned i = 0; i < 8u; i++) {
		uint32_t h = 8u + 16u * i;
		unsigned slave = pw_db16(h);
		if (!slave) break;
		uint32_t entries = 144u + pw_db16(h + 2u), data = 144u + pw_db16(h + 4u);
		unsigned count = pw_db16(h + 6u);
		for (unsigned j = 0; j < count && entries + 24u * (j + 1u) <= PW_CMDDB_SIZE; j++) {
			uint32_t e = entries + 24u * j;
			if (pw_rd(W_DB, e) == key[0] && pw_rd(W_DB, e + 4u) == key[1]) {
				*addr = pw_rd(W_DB, e + 16u);
				if (auxlen) *auxlen = pw_db16(e + 20u);
				if (aux) *aux = data + pw_db16(e + 22u);
				if (slave_out) *slave_out = slave;
				return 0;
			}
		}
	}
	return ENOENT;
}

static int
pw_rpmh_write1_locked(uint32_t addr, uint32_t data)
{
	int chosen = -1;
	for (unsigned t = 0; t < PW_ACTIVE_N && chosen < 0; t++) {
		uint32_t b = PW_TCS_OFF + t * PW_TCS_STRIDE;
		if (pw_rd(W_RSC, b + 0x28u) != 0u && pw_rd(W_RSC, b + 0x24u) == 0u &&
		    pw_rd(W_RSC, b + 0x2cu) == 0u && pw_rd(W_RSC, b + 0x20u) == 0u) chosen = (int)t;
	}
	if (chosen < 0) return EBUSY;
	uint32_t b = PW_TCS_OFF + (uint32_t)chosen * PW_TCS_STRIDE, bit = 1u << (uint32_t)chosen;
	uint32_t irq_en = pw_rd(W_RSC, PW_TCS_OFF);
	pw_wr(W_RSC, PW_TCS_OFF, irq_en & ~bit);
	pw_wr(W_RSC, b + 0x34u, 8u | (1u << 8) | (1u << 16));
	pw_wr(W_RSC, b + 0x38u, addr);
	pw_wr(W_RSC, b + 0x3cu, data);
	pw_wr(W_RSC, b + 0x20u, 1u);
	pw_wr(W_RSC, b + 0x2cu, 1u);
	pw_wr(W_RSC, b + 0x24u, 0u);
	pw_wr(W_RSC, b + 0x24u, 1u << 16);
	pw_wr(W_RSC, b + 0x24u, (1u << 16) | (1u << 24));
	bool done = false;
	for (int us = 0; us < 100000 && !done; us++) {
		uint32_t cs = pw_rd(W_RSC, b + 0x40u);
		done = (cs & 0x10100u) == 0x10100u && pw_rd(W_RSC, b + 0x28u) != 0u;
		if (!done) IODelay(1);
	}
	pw_wr(W_RSC, b + 0x24u, 1u << 16);
	pw_wr(W_RSC, b + 0x24u, 0u);
	pw_wr(W_RSC, b + 0x2cu, 0u);
	pw_wr(W_RSC, b + 0x20u, 0u);
	pw_wr(W_RSC, PW_TCS_OFF + 8u, bit);
	pw_wr(W_RSC, PW_TCS_OFF, irq_en);
	return done ? 0 : ETIMEDOUT;
}

/* pudding_wifi.c:255-270 pandora_rpmh_resource: one VRM (cmd-db slave 4) register. */
static int
wifi_rpmh_vrm(const char *name, uint32_t off, uint32_t val)
{
	lck_mtx_lock(&wifi_rpmh_mtx);
	int err = pw_rpmh_init_locked();
	uint32_t addr = 0;
	unsigned slave = 0;
	if (!err) err = pw_cmddb_find(name, &addr, NULL, NULL, &slave);
	if (!err && slave != 4u) err = EINVAL;
	if (!err) err = pw_rpmh_write1_locked(addr + off, val);
	lck_mtx_unlock(&wifi_rpmh_mtx);
	if (err) WUJI_LOG("wuji wifi: RPMh VRM %s+%#x=%u failed: %d\n", name, off, val, err);
	return err;
}

/* pudding_wifi.c:272-296 pandora_rpmh_arc: the first ARC level at or above vlvl. */
static int
wifi_rpmh_arc(const char *name, uint32_t vlvl)
{
	lck_mtx_lock(&wifi_rpmh_mtx);
	int err = pw_rpmh_init_locked();
	uint32_t addr = 0, aux = 0, len = 0;
	unsigned slave = 0;
	if (!err) err = pw_cmddb_find(name, &addr, &aux, &len, &slave);
	if (!err && (slave != 3u || len < 2u)) err = EINVAL;
	if (!err) {
		uint32_t hlvl = 0, n = len / 2u;
		for (; hlvl < n; hlvl++) if (pw_db16(aux + 2u * hlvl) >= vlvl) break;
		if (hlvl == n) hlvl = n - 1u;
		err = pw_rpmh_write1_locked(addr, hlvl);
	}
	lck_mtx_unlock(&wifi_rpmh_mtx);
	if (err) WUJI_LOG("wuji wifi: RPMh ARC %s=%u failed: %d\n", name, vlvl, err);
	return err;
}

/* ---- RPMh resources milestone 1 votes ---- */
struct wifi_rail { char name[8]; uint16_t mv; uint8_t mode; };
/* pudding_wifi.c:572-578: CNSS vreg order with the DT voltages; mode only where the provider defines one (5 = PMIC LDO OPM). */
static const struct wifi_rail wifi_rails[7] WIFI_CONST = {
    {"L3G_E0", 1200, 5}, {"L3K_E1", 1200, 7}, {"L2G_E0", 1800, 5}, {"S2J_E1", 892, 0}, {"S8F_E0", 1876, 0}, {"S7F_E0", 1328, 7},
    {"S1J_E1", 892, 0},
};
static const char wifi_c1a[] WIFI_CONST = "C1A_E0";
static const char wifi_lmx[] WIFI_CONST = "lmx.lvl";
static const char wifi_rfclka1[] WIFI_CONST = "rfclka1";   /* WujiBt.cpp's name for the same rf_clk1: logged for comparison only */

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
	/* Reviewer addition (reads only: RSC DRV2 id, cmd-db): every resource milestone 1 votes, so a survey-only boot shows a missing
	 * name (C1A_E0 here vs rfclka1 in WujiBt.cpp for the same rf_clk1; lmx.lvl) before any write. Slave 4 = VRM, 3 = ARC. */
	WIFI_STEP("survey: cmd-db");
	lck_mtx_lock(&wifi_rpmh_mtx);
	int db = pw_rpmh_init_locked();
	for (unsigned i = 0; !db && i < 10; i++) {
		const char *name = i < 7 ? wifi_rails[i].name : i == 7 ? wifi_c1a : i == 8 ? wifi_lmx : wifi_rfclka1;
		uint32_t addr = 0, len = 0;
		unsigned slave = 0;
		int e = pw_cmddb_find(name, &addr, NULL, &len, &slave);
		WUJI_LOG("wuji wifi: cmd-db %s: %d addr %#x slave %u aux %u\n", name, e, addr, slave, len);
	}
	lck_mtx_unlock(&wifi_rpmh_mtx);
	if (db) WUJI_LOG("wuji wifi: cmd-db/RSC not usable: %d (milestone 1 would stop at its first RPMh vote)\n", db);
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
	for (unsigned i = 0; i < 7; i++) {
		WIFI_TRY(wifi_rpmh_vrm(wifi_rails[i].name, 0, wifi_rails[i].mv));
		if (wifi_rails[i].mode) WIFI_TRY(wifi_rpmh_vrm(wifi_rails[i].name, 8, wifi_rails[i].mode));
		WIFI_TRY(wifi_rpmh_vrm(wifi_rails[i].name, 4, 1));
	}
	WIFI_TRY(wifi_rpmh_vrm(wifi_c1a, 4, 1));
	WIFI_TRY(wifi_modify(W_SW, 0, 0x3c, 1u << 2));        /* gpio18 wcn_sw_ctrl (cnss_wlan_sw_ctrl) */
	WIFI_TRY(wifi_modify(W_SW, 0x1000, 0x3c, 1u << 2));   /* gpio19 wcn_sw (cnss_wlan_sw_ctrl_wl_cx) */
	WIFI_TRY(wifi_pin(W_SOL, 0, 0, 1, 1, 0));             /* gpio204 host-sol: pull down, 4 mA, low */
	WIFI_TRY(wifi_pin(W_SOL, 0x1000, 0, 0, 0, -1));       /* gpio205 dev-sol: input */
	WIFI_TRY(wifi_pin(W_PERST, 0x1000, 1, 3, 0, -1));     /* gpio103 pcie0_clk_req_n, pull up */
	WIFI_TRY(wifi_pin(W_PERST, 0x2000, 0, 3, 0, -1));     /* gpio104 WAKE, pull up */
	WIFI_TRY(wifi_pin(W_EN, 0, 0, 3, 7, 1));              /* gpio16 cnss_wlan_en_active: pull up, 16 mA, high */
	wifi_sleep(NULL, 1000);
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
	WIFI_TRY(wifi_rpmh_arc(wifi_lmx, 384));   /* GCC's mx provider init-voltage-level */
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
static int
wifi_bar_gate(void)
{
	uint32_t ltssm = 0, elbi = 0, link = 0, cmd = 0;
	uint64_t end = wifi_now(NULL) + 20000;
	for (;;) {
		WIFI_TRY(wifi_rd(W_PARF, 0x1b0, &ltssm));
		WIFI_TRY(wifi_rd(W_DBI, 0xf28, &elbi));
		WIFI_TRY(wifi_rd(W_DBI, 0x80, &link));
		unsigned state = ltssm & 0x3f;
		if (elbi != ~0u && (elbi & 0x400) && link != ~0u && (link & 1u << 29) && (state == 0x11 || state == wifi_ltssm_up)) break;
		if (wifi_now(NULL) >= end) {
			WUJI_LOG("wuji wifi: BAR0 gate: link down: PARF LTSSM %#x (%#x at link-up) ELBI %#x LNKSTA %#x; no BAR0 access\n",
			    ltssm, wifi_ltssm_up, elbi, link);
			wifi_fault = 1;
			return ENETDOWN;
		}
		wifi_sleep(NULL, 1000);
	}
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

/* ---- milestone 2 draft: own SMMU context for SID 0x1401, firmware, BHI SBL (pudding_wifi.c:454-466, 847-1123, 1366-1520) ---- */
#define WIFI_IOVA        0x20000000ull
#define WIFI_DMA_BYTES   0x920000u
#define WIFI_DMA_LIMIT   0x30000000ull
#define WIFI_TABLE_BYTES 0x90000u
#define WIFI_MSI_OFFSET  0x808000u
/* Android /vendor/firmware_mnt/image/peach/amss20.bin, staged by the Data addon (gpu-addon=1) as WujiSoccpStart.c's soccp files. */
static const char wifi_fw_path[] WIFI_CONST = "/private/var/ngpu/firmware/qcom/peach/amss20.bin";

struct wifi_dma_state {
	ArmSmmu4KIo io;
	ArmSmmu4KConfig tcfg;
	ArmSmmu4KResult tres;
	ArmSmmu4KContextConfig ctx;
	ArmSmmu4KStreamState stream;
	ArmSmmu4KStreamResult sres;
	PeachMhiFirmware fw;
	PeachMhiIo mhi;
	vm_offset_t arena, tables;
	uint64_t arena_pa, tables_pa, context_offset, check_at;
	uint32_t context_control;
	unsigned bank, slot;
	vnode_t fw_vp;
	uint64_t fw_bytes;
};

static int wifi_smmu_read32(void *c, size_t o, uint32_t *v) {(void)c; return wifi_rd(W_SMMU, o, v);}
static int wifi_smmu_write32(void *c, size_t o, uint32_t v) {(void)c; return wifi_wr(W_SMMU, o, v);}
static int wifi_smmu_read64(void *c, size_t o, uint64_t *v) {(void)c; return wifi_access(W_SMMU, o, v, 0, 1);}
static int wifi_smmu_write64(void *c, size_t o, uint64_t v) {(void)c; return wifi_access(W_SMMU, o, &v, 1, 1);}
static int wifi_smmu_barrier(void *c) {(void)c; __asm__ volatile("dsb sy" ::: "memory"); return wifi_fault ? EIO : 0;}

/* pudding_wifi.c:859-877. */
static vm_offset_t
wifi_contig(size_t bytes, uint64_t *pa)
{
	vm_offset_t va = 0;
	if (kmem_alloc_contig(kernel_map, &va, bytes, PAGE_MASK, 0, 0, KMA_DATA | KMA_ZERO | KMA_PERMANENT,
	    VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) return 0;
	*pa = ptoa_64(pmap_find_phys(kernel_pmap, va));
	return va;
}
static void
wifi_nocache(vm_offset_t va, size_t bytes)
{
	for (size_t off = 0; off < bytes; off += PAGE_SIZE) pmap_set_cache_attributes(pmap_find_phys(kernel_pmap, va + off), VM_WIMG_WCOMB);
	__asm__ volatile("dsb sy" ::: "memory");
}

/* pudding_wifi.c:878-975 wifi_dma_locked: a free exact stream slot and a disabled bank no valid S2CR references, scanned down from
 * banks - 2 (bank 0 and banks in use skipped; wuji's firmware banks are 0-5, the touch GPI reuses 3), own 4K tables for
 * [WIFI_IOVA, +WIFI_DMA_BYTES), SID 0x1401 attached. Endpoint bus mastering is off throughout. */
static int
wifi_dma_setup(struct wifi_dma_state *d)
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
	WUJI_LOG("wuji wifi: SMMU %u slots %u banks: SID 0x1401 -> slot %u, bank %u (at %#llx), ASID %u\n", slots, banks, d->slot, d->bank,
	    cbbase + d->bank * page, asid);
	d->io = (ArmSmmu4KIo){NULL, wifi_windows[W_SMMU].bytes, wifi_smmu_read32, wifi_smmu_read64, wifi_smmu_write32, wifi_smmu_write64,
	    wifi_smmu_barrier};
	WIFI_TRY(wifi_wr(W_SMMU, 0xc00 + d->slot * 4, 2u << 16));   /* the free slot's S2CR faults before anything is attached */
	ArmSmmu4KStream route = {d->slot, 0x1401};
	if (ArmSmmu4KCheckFaultedStreams(&d->io, &route, 1, d->bank, &d->sres) != ArmSmmu4KSuccess) return EBUSY;
	d->arena = wifi_contig(WIFI_DMA_BYTES, &d->arena_pa);
	d->tables = wifi_contig(WIFI_TABLE_BYTES, &d->tables_pa);
	if (!d->arena || !d->tables) return ENOMEM;
	wifi_nocache(d->arena, WIFI_DMA_BYTES);
	static const uint8_t widths[6] WIFI_CONST = {32, 36, 40, 42, 44, 48};
	unsigned encoding = (id2 >> 4) & 15;
	if (encoding >= sizeof(widths) || (d->arena_pa + WIFI_DMA_BYTES) >> widths[encoding] ||
	    (d->tables_pa + WIFI_TABLE_BYTES) >> widths[encoding]) return ENOTSUP;
	d->tcfg = (ArmSmmu4KConfig){32, widths[encoding], d->tables_pa, (WIFI_DMA_LIMIT - WIFI_IOVA) / 0x1000};
	ArmSmmu4KRange range = {WIFI_IOVA, d->arena_pa, WIFI_DMA_BYTES, ArmSmmu4KRead | ArmSmmu4KWrite, 0, 2};
	if (ArmSmmu4KBuild(&d->tcfg, &range, 1, (uint64_t *)d->tables, WIFI_TABLE_BYTES / 0x1000, &d->tres) != ArmSmmu4KSuccess)
		return ENOTSUP;
	clean_dcache64(d->tables_pa, WIFI_TABLE_BYTES, TRUE);
	d->ctx = (ArmSmmu4KContextConfig){&d->tcfg, NULL, &d->tres, NULL, id0, id2, asid, 0, 0, 0};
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
	WUJI_LOG("wuji wifi: SID 0x1401 -> bank %u slot %u ASID %u, IOVA %#llx/%#x at pa %#llx\n", d->bank, d->slot, asid, WIFI_IOVA,
	    WIFI_DMA_BYTES, d->arena_pa);
	wifi_phase = 4;
	return 0;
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

/* pudding_wifi.c:298-348 pandora_firmware_pread, with the vnode kept open for the staging. */
static int
wifi_fw_open(struct wifi_dma_state *d)
{
	vfs_context_t ctx = vfs_context_kernel();
	int err = vnode_open(wifi_fw_path, FREAD, 0, 0, &d->fw_vp, ctx);
	if (err) {d->fw_vp = NULLVP; return err;}
	struct vnode_attr va;
	VATTR_INIT(&va);
	VATTR_WANTED(&va, va_data_size);
	err = vnode_getattr(d->fw_vp, &va, ctx);
	d->fw_bytes = (!err && VATTR_IS_SUPPORTED(&va, va_data_size)) ? va.va_data_size : 0;
	if (!err && (vnode_vtype(d->fw_vp) != VREG || !d->fw_bytes)) err = EINVAL;
	if (err) {(void)vnode_close(d->fw_vp, FREAD, ctx); d->fw_vp = NULLVP;}
	return err;
}
static void
wifi_fw_close(struct wifi_dma_state *d)
{
	if (d->fw_vp != NULLVP) (void)vnode_close(d->fw_vp, FREAD, vfs_context_kernel());
	d->fw_vp = NULLVP;
}
static int
wifi_fw_read(void *c, uint64_t off, void *buf, size_t len)
{
	struct wifi_dma_state *d = c;
	if (d->fw_vp == NULLVP || !buf || off > d->fw_bytes || len > d->fw_bytes - off || len > (size_t)INT32_MAX) return EINVAL;
	vfs_context_t ctx = vfs_context_kernel();
	int resid = 0;
	int err = vn_rdwr(UIO_READ, d->fw_vp, (caddr_t)buf, (int)len, (off_t)off, UIO_SYSSPACE, IO_NOAUTH | IO_UNIT,
	    vfs_context_ucred(ctx), &resid, vfs_context_proc(ctx));
	return err ? err : (resid ? EIO : 0);
}

static int wifi_bar_read(void *c, uint32_t o, uint32_t *v) {(void)c; WIFI_TRY(wifi_dma_health()); return wifi_rd(W_BAR, o, v);}
static int wifi_bar_write(void *c, uint32_t o, uint32_t v) {(void)c; WIFI_TRY(wifi_dma_health()); return wifi_wr(W_BAR, o, v);}
static void wifi_dma_sync(void *c, const PeachMhiDma *dma, size_t bytes)
{
	(void)c; (void)dma; (void)bytes;   /* the arena has only normal-NC CPU mappings */
	__asm__ volatile("dsb sy" ::: "memory");
}
static PeachMhiDma wifi_dma_part(struct wifi_dma_state *d, size_t offset, size_t bytes)
{
	return (PeachMhiDma){(void *)(d->arena + offset), WIFI_IOVA + offset, bytes};
}

/* pudding_wifi.c:1366-1385 wifi_stage_firmware. */
static int
wifi_stage_firmware(struct wifi_dma_state *d)
{
	WIFI_STEP("stage Peach firmware");
	uint64_t bytes = d->fw_bytes;
	if (bytes <= PEACH_MHI_SEGMENT_BYTES) return EINVAL;
	uint64_t amss = bytes - PEACH_MHI_SEGMENT_BYTES;
	unsigned count = (unsigned)((amss + PEACH_MHI_SEGMENT_BYTES - 1) / PEACH_MHI_SEGMENT_BYTES);
	if (count > PEACH_MHI_MAX_SEGMENTS || (count + 1ull) * PEACH_MHI_SEGMENT_BYTES > 0x800000) return EFBIG;
	d->fw.sbl = wifi_dma_part(d, 0, PEACH_MHI_SEGMENT_BYTES);
	for (unsigned i = 0; i < count; i++)
		d->fw.amss[i] = wifi_dma_part(d, (i + 1) * PEACH_MHI_SEGMENT_BYTES, PEACH_MHI_SEGMENT_BYTES);
	d->fw.vectors = wifi_dma_part(d, 0x800000, 0x1000);
	int err = peach_mhi_firmware_stage(&d->fw, wifi_fw_read, d, bytes);
	WUJI_LOG("wuji wifi: firmware stage %d: %llu bytes, %u AMSS segments\n", err, bytes, count);
	if (err) return EINVAL;
	wifi_phase = 5;
	return 0;
}

/* pudding_wifi.c:1093-1123 wifi_enable_poll_msi: MSI on, aimed at an owned arena word (polled), never at a GIC doorbell. */
static int
wifi_enable_poll_msi(struct wifi_dma_state *d)
{
	uint32_t cap, data, check;
	WIFI_STEP("polled MSI");
	if (!wifi_msi_cap || !d->arena) return ENOTSUP;
	WIFI_TRY(wifi_rd(W_CFG, wifi_msi_cap, &cap));
	if ((cap & 255) != 5 || (cap & 1u << 16) || ((cap >> 17) & 7) != 5) return ENOTSUP;
	unsigned wide = !!(cap & 1u << 23), mask = !!(cap & 1u << 24);
	unsigned data_off = wifi_msi_cap + (wide ? 12 : 8);
	unsigned mask_off = wifi_msi_cap + (wide ? 16 : 12);
	uint32_t address = (uint32_t)(WIFI_IOVA + WIFI_MSI_OFFSET);
	*(volatile uint32_t *)(d->arena + WIFI_MSI_OFFSET) = 0;
	__asm__ volatile("dsb sy" ::: "memory");
	if (mask) WIFI_TRY(wifi_wr(W_CFG, mask_off, 0xffffffffu));
	WIFI_TRY(wifi_wr(W_CFG, wifi_msi_cap + 4, address));
	if (wide) WIFI_TRY(wifi_wr(W_CFG, wifi_msi_cap + 8, 0));
	WIFI_TRY(wifi_rd(W_CFG, data_off, &data));
	WIFI_TRY(wifi_wr(W_CFG, data_off, data & 0xffff0000u));
	cap = (cap & ~(7u << 20 | 1u << 26)) | 5u << 20 | 1u << 16;
	WIFI_TRY(wifi_wr(W_CFG, wifi_msi_cap, cap));
	WIFI_TRY(wifi_rd(W_CFG, wifi_msi_cap, &check));
	if (check != cap) return EIO;
	WIFI_TRY(wifi_rd(W_CFG, wifi_msi_cap + 4, &check));
	if (check != address) return EIO;
	if (mask) {
		WIFI_TRY(wifi_wr(W_CFG, mask_off, 0));
		WIFI_TRY(wifi_rd(W_CFG, mask_off, &check));
		if (check) return EIO;
	}
	WUJI_LOG("wuji wifi: MSI 32 vectors -> owned IOVA %#x (polled)\n", address);
	return 0;
}

/* pudding_wifi.c:1493-1511 wifi_boot_firmware up to the SBL; then the execution environment is watched for 5 s. */
static int
wifi_boot_sbl(struct wifi_dma_state *d)
{
	WIFI_TRY(wifi_stage_firmware(d));
	WIFI_TRY(wifi_enable_poll_msi(d));
	WIFI_STEP("BHI SBL download");
	d->mhi = (PeachMhiIo){d, wifi_bar_read, wifi_bar_write, wifi_dma_sync, wifi_now, wifi_sleep, wifi_windows[W_BAR].bytes,
	    WIFI_IOVA, WIFI_DMA_LIMIT - WIFI_IOVA};
	uint32_t command, session;
	read_random(&session, sizeof(session));
	session = (session & 0x3fffffffu) | 1;
	WIFI_TRY(wifi_rd(W_CFG, 4, &command));
	WIFI_TRY(wifi_wr(W_CFG, 4, (command & 0xffff) | 6));   /* bus mastering on: the endpoint reads the SBL through SID 0x1401 */
	int err = peach_mhi_download_sbl(&d->fw, &d->mhi, session);
	wuji_wifi_stats[5] = (int32_t)d->fw.last_status;
	WUJI_LOG("wuji wifi: BHI SBL download %d, status %#x (bhi %#x bhie %#x)\n", err, d->fw.last_status, d->fw.bhi, d->fw.bhie);
	if (err) return EIO;
	wifi_phase = 6;
	uint32_t last = ~0u;
	for (unsigned ms = 0; ms < 5000; ms += 10) {
		uint32_t ee = 0, status = 0;
		WIFI_TRY(wifi_bar_read(NULL, d->fw.bhi + 0x28, &ee));
		WIFI_TRY(wifi_bar_read(NULL, 0x48, &status));
		if ((ee << 16 | ((status >> 8) & 0xff)) != last) {
			last = ee << 16 | ((status >> 8) & 0xff);
			WUJI_LOG("wuji wifi: %u ms after BHI: ee %u MHI state %u status %#x msi word %#x\n", ms, ee, (status >> 8) & 0xff, status,
			    *(volatile uint32_t *)(d->arena + WIFI_MSI_OFFSET));
		}
		wuji_wifi_stats[4] = (int32_t)ee;
		wuji_wifi_stats[7] = (int32_t)status;
		IOSleep(10);
	}
	return wuji_wifi_stats[4] == 1 ? 0 : ETIMEDOUT;
}

/* ---- the worker ---- */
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

static int
wifi_run(void)
{
	struct wifi_dma_state *d = NULL;
	if ((wifi_flags & WUJI_F_WIFI_FW) && !(wifi_flags & WUJI_F_WIFI_SURVEY)) {
		/* As pudding_wifi.c:1690-1709: the firmware before power-up, or PBL times out waiting for BHI. */
		WIFI_STEP("wait for the Data addon");
		for (unsigned s = 0; native_gpu_addon_stage < 1 && s < 180; s++) IOSleep(1000);
		d = IOMallocZeroData(sizeof(*d));
		if (!d) return ENOMEM;
		d->fw_vp = NULLVP;
		int err = native_gpu_addon_stage < 1 ? EAGAIN : wifi_fw_open(d);
		WUJI_LOG("wuji wifi: %s: %d (%llu bytes)\n", wifi_fw_path, err, d->fw_bytes);
		if (err) {IOFreeData(d, sizeof(*d)); return err;}
	}
	int err = wifi_milestone1();
	if (err == ECANCELED) err = 0;
	if (err || !d) {
		if (d) {wifi_fw_close(d); IOFreeData(d, sizeof(*d));}
		return err;
	}
	/* Milestone 2 draft. Everything handed to the endpoint stays mapped and allocated for the rest of the boot, also on failure
	 * (pudding's rule: nothing is freed while the endpoint might still master the bus): d is never freed from here. */
	wifi_dmas = d;
	err = wifi_dma_setup(d);
	if (!err) err = wifi_boot_sbl(d);
	else wifi_dmas = NULL;
	wifi_fw_close(d);
	if (!err) WUJI_LOG("wuji wifi: milestone 2a PASS: Peach in SBL\n");
	return err;
}

static void
wifi_thread(void *unused, wait_result_t result)
{
	(void)unused; (void)result;
	/* TouchProbe.cpp's thread votes L4B_E0 through the same RSC TCSes and writes SMRs (20 s after its start): let it finish. */
	IOSleep(25000);
	unsigned touch = 0;
	static const char touch_arg[] WIFI_CONST = "wuji-touch";
	PE_parse_boot_argn(touch_arg, &touch, sizeof(touch));
	/* Its step 2 never returns while touch works (touchLoop): [4] (detect tries) is set after its RPMh vote and SMR writes. */
	for (unsigned s = 0; touch == 2 && wuji_touch_stats[0] >= 0 && wuji_touch_stats[0] < 4 && !wuji_touch_stats[4] && s < 60; s++)
		IOSleep(1000);
	WIFI_STEP("start");
	WUJI_LOG("wuji wifi: start, wuji-f %#x (touch state %d)\n", wifi_flags, wuji_touch_stats[0]);
	int err = wifi_run();
	wuji_wifi_stats[1] = err;
	wuji_wifi_stats[0] = err ? -(int32_t)wifi_phase - 1 : (int32_t)wifi_phase;
	if (err) WUJI_LOG("wuji wifi: stopped in %s (phase %u): %d\n", wifi_step, wifi_phase, err);
	thread_terminate(current_thread());
}

/* Called once from LegacyDisplayProbe.cpp native_legacy_display_late_probe, after wuji_battery_start(). Returns at once. */
void
wuji_wifi_start(void)
{
	uint32_t f = 0;
	static const char f_arg[] WIFI_CONST = "wuji-f";
	PE_parse_boot_argn(f_arg, &f, sizeof(f));
	if (!(f & WUJI_F_WIFI) || wifi_flags) return;
	wifi_flags = f;
	thread_t thread;
	if (kernel_thread_start(wifi_thread, NULL, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
