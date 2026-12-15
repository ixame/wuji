/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Loading and starting wuji's SOCCP ourselves (boot argument wuji-battery=3), for when the boot stages left it stopped. Called by
 * WujiSoccp.cpp's thread after our SMP2P item 616 exists (the SOCCP looks for it when it boots) and before GLINK; that thread then waits
 * for slave-kernel ready as it does for any start (qcom_q6v5_wait_for_start, 5 s).
 *
 * The start is Linux's qcom_q6v5_pas.c with the Kaanapali SoCCP data (kaanapali_soccp_resource, "remoteproc: qcom_q6v5_pas: Add SoCCP
 * node on Kaanapali", v7): pas_id 51, dtb_pas_id 0x41, soccp.mbn and soccp_dtb.mbn, proxy power domains cx and mx, crash item 656,
 * early_boot (the boot loaders normally start it). Android's wuji.dts agrees: remoteproc-soccp@a3380000 firmware-name "soccp.mbn",
 * "soccp_dtb.mbn", memory-region soccp_region@a03d0000 + 0x500000 and soccp_dtb_region@a08d0000 + 0x40000, cx-supply VDD_CX_LEVEL and
 * mx-supply VDD_MX_LEVEL with cx/mx-uV-uA <0x40 0> (RPMh level 64, LOW_SVS), clock xo only, and no qcom,qmp: unlike the ADSP there is no
 * AOSS load_state and no interconnect vote. Order (qcom_pas_load, then qcom_pas_start): DTB image init and load, [proxy votes], DTB
 * auth_and_reset, main image init and load, main auth_and_reset; on failure after the DTB reset, PAS_SHUTDOWN of the DTB.
 *
 * Taken over:
 *   - data-a-live wsl/pandora_adsp.c: scm_smc (yielding SMC, INTERRUPTED resume, WAITQ_SLEEP via GET_WQ_CTX / RESUME), the PAS loader
 *     pas_load (32-bit ELF, hash segment, relocatable images with PAS_MEM_SETUP, split .mdt/.bNN or a whole .mbn, metadata in plain
 *     contiguous memory: "No SHM bridge of our own: the SM8850 kernel's qcom_scm_pas_init_image says the hypervisor creates the bridge
 *     for PIL metadata itself"), pas_auth, and the RPMh ARC vote (cmd-db lookup, one write through a free apps DRV2 TCS).
 *   - WujiGpu.c's pandora_pas_load_auth as wuji runs it (gpu11, apfs-50..52: zap PAS 13 init/mem_setup/auth all 0): a write-combined
 *     mapping of a carveout hangs the core under Gunyah, so each segment is laid out in an ordinary buffer and stored with aligned 32-bit
 *     stores through a Device mapping; and its SCM lock, shared so the GPU's and the SOCCP's calls never meet in TrustZone (pandora adsp1:
 *     two concurrent callers left every later call at WAITQ_SLEEP).
 *   - UniXNU-sheng's WifiFirmware.c: the files are read at run time from the Data volume, where the kernel writes the GPU addon's files
 *     (gpu-addon=1) once it is mounted (native_gpu_addon_stage >= 1). Nothing is embedded: the kernel's __TEXT and __DATA are full, and
 *     the image is the tablet's own (proprietary, never in a repository). The build adds the pulled files to the addon below
 *     firmware/qcom/soccp (UniXNU scripts/addon-add-dir.py), so they land in WUJI_SOCCP_FW_ROOT.
 *
 * Not done (default off or left to the device test): the proxy votes. Under UniXNU no aggregator owns the apps DRV2 ARC votes: a vote of
 * 64 on cx.lvl would replace whatever the boot stages left there (the DT's proxy consumer holds 0x180) and could lower CX under the GPU
 * and display. wuji-soccp-votes=1 votes both at 0x180 (384, the boot proxy level, at or above 64) and never takes them back.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/errno.h>
#include <sys/proc.h>
#include <sys/vnode.h>
#include <sys/fcntl.h>
#include <sys/uio.h>
#include <sys/kauth.h>
#include <mach/mach_time.h>
#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/kalloc.h>
#include <pexpert/pexpert.h>
#include <vm/pmap.h>
#include <vm/vm_kern.h>
#include <vm/vm_kern_xnu.h>     /* wuji: xnu-12377 declares kmem_alloc_contig and KMA_* here (as WujiGpu.c) */
#include <arm/caches_internal.h>
#include "WujiLog.h"

extern ppnum_t pmap_find_phys(pmap_t pmap, addr64_t va);
extern vm_offset_t ml_io_map(vm_offset_t, vm_size_t);
extern vm_offset_t ml_io_map_unmappable(vm_offset_t, vm_size_t, uint32_t);
extern void ml_io_unmap(vm_offset_t, vm_size_t);
extern volatile int native_gpu_addon_stage;               /* kern_exec.c: the addon's files are on the Data volume */
extern lck_mtx_t pg_scm_lock __attribute__((weak_import)); /* WujiGpu.c: absent when the build has no GPU firmware */
int wuji_soccp_pas_start(void);
void wuji_soccp_pas_stop(void);

#define WUJI_SOCCP_FW_ROOT "/private/var/ngpu/firmware/qcom/soccp"
#define SO_PAS_MAIN      51u             /* kaanapali_soccp_resource .pas_id */
#define SO_PAS_DTB       0x41u           /* .dtb_pas_id */
#define SO_MEM_PA        0xa03d0000ull   /* wuji DT soccp_region@a03d0000 */
#define SO_MEM_SIZE      0x500000ull
#define SO_DTB_PA        0xa08d0000ull   /* wuji DT soccp_dtb_region@a08d0000 */
#define SO_DTB_SIZE      0x40000ull
#define SO_RSC_PA        0x18920000u     /* wuji DT apps_rsc reg drv-2 (pandora AD_RSC_PA) */
#define SO_CMDDB_PA      0x81c60000u     /* wuji DT aop_cmd_db_region@81c60000 (pandora AD_CMDDB_PA) */
#define SO_CMDDB_SIZE    0x20000u
#define SO_PROXY_LEVEL   0x180u          /* wuji DT VDD_CX_LEVEL / VDD_MX_LEVEL qcom,proxy-consumer-voltage */
#define SO_ADDON_WAIT_S  600u            /* the Data volume and its addon come with the user space */

/* ---- SCM (pandora_adsp.c scm_smc_raw / scm_smc, unchanged but for the shared lock) ---------------------------------------- */

struct scm_res {
	uint64_t a0, a1, a2, a3;
};

static void
scm_smc_raw(uint64_t fn, uint64_t arginfo, uint64_t x2, uint64_t x3, uint64_t x4, uint64_t x5, struct scm_res *res)
{
	uint64_t a0 = fn, a6 = 0;
	for (int tries = 0; tries < 100000; tries++) {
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
		if (r0 != 1) {           /* QCOM_SCM_INTERRUPTED */
			return;
		}
		a0 = 1;
		a6 = r6;
	}
}

#define SCM_FN(svc, cmd)  ((1ULL << 30) | (2ULL << 24) | (((uint64_t)(svc) & 0xff) << 8) | ((cmd) & 0xff))
#define SCM_ARGS(n)       ((uint64_t)(n) & 0xf)
#define SCM_RW            2u
#define SCM_WAITQ_SLEEP   2u
#define SCM_SVC_WAITQ     0x24u
#define SCM_WAITQ_RESUME  0x02u
#define SCM_WAITQ_GET_CTX 0x03u
#define SCM_WAKE_ONE      1u

LCK_GRP_DECLARE(so_scm_grp, "wuji_soccp_scm");
LCK_MTX_DECLARE(so_scm_lock, &so_scm_grp);

static void
scm_smc(uint64_t fn, uint64_t arginfo, uint64_t x2, uint64_t x3, uint64_t x4, uint64_t x5, struct scm_res *res)
{
	/* wuji: WujiGpu.c's lock when it is linked, so one SCM call at a time in the whole kernel (pandora's ad_scm_lock). */
	lck_mtx_t *lock = &pg_scm_lock ? &pg_scm_lock : &so_scm_lock;
	lck_mtx_lock(lock);
	scm_smc_raw(fn, arginfo, x2, x3, x4, x5, res);
	for (unsigned n = 0; res->a0 == SCM_WAITQ_SLEEP && n < 16; n++) {
		uint64_t call = res->a2;
		struct scm_res w = {0, 0, 0, 0};
		for (unsigned ms = 0; ms < 5000; ms++) {
			scm_smc_raw(SCM_FN(SCM_SVC_WAITQ, SCM_WAITQ_GET_CTX), SCM_ARGS(0), 0, 0, 0, 0, &w);
			if (w.a0 == 0 && w.a2 == SCM_WAKE_ONE) {
				break;
			}
			delay(1000);
		}
		scm_smc_raw(SCM_FN(SCM_SVC_WAITQ, SCM_WAITQ_RESUME), SCM_ARGS(1), call, 0, 0, 0, res);
	}
	lck_mtx_unlock(lock);
}

/* ---- RPMh ARC vote (pandora_adsp.c cmddb_find, rpmh_write1, arc_vote; only with wuji-soccp-votes=1) ------------------------ */

static vm_offset_t so_rsc, so_db;

static uint32_t
so_rd(vm_offset_t b, uint32_t o)
{
	uint32_t v = *(volatile uint32_t *)(b + o);
	__asm__ volatile ("dmb oshld" ::: "memory");
	return v;
}

static void
so_wr(vm_offset_t b, uint32_t o, uint32_t v)
{
	__asm__ volatile ("dmb oshst" ::: "memory");
	*(volatile uint32_t *)(b + o) = v;
	__asm__ volatile ("dsb osh" ::: "memory");
}

static uint16_t
db16(uint32_t off)
{
	return (uint16_t)(so_rd(so_db, off & ~3u) >> (8u * (off & 3u)));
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
		for (unsigned j = 0; j < count && entries + 24 * (j + 1) <= SO_CMDDB_SIZE; j++) {
			uint32_t e = entries + 24 * j;
			if (so_rd(so_db, e) == key[0] && so_rd(so_db, e + 4) == key[1]) {
				*addr = so_rd(so_db, e + 16);
				*auxlen = db16(e + 20);
				*aux = data + db16(e + 22);
				return 0;
			}
		}
	}
	return ENOENT;
}

static int
rpmh_write1(uint32_t addr, uint32_t data)
{
	const uint32_t tcs = 0xd00, stride = 0x2a0;
	int chosen = -1;
	for (unsigned t = 0; t < 3 && chosen < 0; t++) {
		uint32_t b = tcs + t * stride;
		if (so_rd(so_rsc, b + 0x28) != 0 && so_rd(so_rsc, b + 0x24) == 0 &&
		    so_rd(so_rsc, b + 0x2c) == 0 && so_rd(so_rsc, b + 0x20) == 0) {
			chosen = (int)t;
		}
	}
	if (chosen < 0) {
		return EBUSY;
	}
	uint32_t b = tcs + (uint32_t)chosen * stride, bit = 1u << chosen;
	uint32_t irq_en = so_rd(so_rsc, tcs + 0);
	so_wr(so_rsc, tcs + 0, irq_en & ~bit);
	so_wr(so_rsc, b + 0x34, 8u | (1u << 8) | (1u << 16));   /* msgid: write, response */
	so_wr(so_rsc, b + 0x38, addr);
	so_wr(so_rsc, b + 0x3c, data);
	so_wr(so_rsc, b + 0x20, 1);      /* wait for completion */
	so_wr(so_rsc, b + 0x2c, 1);      /* command 0 enabled */
	so_wr(so_rsc, b + 0x24, 0);
	so_wr(so_rsc, b + 0x24, 1u << 16);
	so_wr(so_rsc, b + 0x24, (1u << 16) | (1u << 24));
	bool done = false;
	for (int us = 0; us < 100000 && !done; us++) {
		uint32_t cs = so_rd(so_rsc, b + 0x40);
		done = (cs & 0x10100u) == 0x10100u && so_rd(so_rsc, b + 0x28) != 0;
		if (!done) {
			delay(1);
		}
	}
	so_wr(so_rsc, b + 0x24, 1u << 16);
	so_wr(so_rsc, b + 0x24, 0);
	so_wr(so_rsc, b + 0x2c, 0);
	so_wr(so_rsc, b + 0x20, 0);
	so_wr(so_rsc, tcs + 8, bit);
	so_wr(so_rsc, tcs + 0, irq_en);
	return done ? 0 : ETIMEDOUT;
}

/* ARC: the vote is the index of the first level in the aux table at or above vlvl. */
static int
arc_vote(const char *res, uint32_t vlvl)
{
	uint32_t addr = 0, aux = 0, len = 0;
	int err = cmddb_find(res, &addr, &aux, &len);
	if (err || len < 2) {
		return err ? err : EINVAL;
	}
	uint32_t hlvl = 0, n = len / 2, got = 0;
	for (; hlvl < n; hlvl++) {
		got = db16(aux + 2 * hlvl);
		if (got >= vlvl) {
			break;
		}
	}
	if (hlvl == n) {
		hlvl = n - 1;
	}
	err = rpmh_write1(addr, hlvl);
	WUJI_LOG("soccp: ARC %s %#x vote %u (level %u) -> %d\n", res, addr, hlvl, got, err);
	return err;
}

/* ---- firmware files (UniXNU-sheng WifiFirmware.c sheng_wifi_firmware_read, another directory and no name list) ------------- */

static int
fw_read(const char *name, uint8_t **data, size_t *size)
{
	*data = NULL; *size = 0;
	if (native_gpu_addon_stage < 1) return EAGAIN;
	char path[160]; snprintf(path, sizeof(path), "%s/%s", WUJI_SOCCP_FW_ROOT, name);
	vfs_context_t ctx = vfs_context_kernel(); vnode_t vp = NULL;
	int error = vnode_open(path, FREAD, 0, 0, &vp, ctx);
	uint8_t *buffer = NULL; size_t length = 0;
	if (!error) {
		struct vnode_attr va; VATTR_INIT(&va); VATTR_WANTED(&va, va_data_size);
		error = vnode_getattr(vp, &va, ctx);
		if (!error && (vnode_vtype(vp) != VREG || !va.va_data_size || va.va_data_size > 32u * 1024 * 1024)) error = EINVAL;
		if (!error) {
			length = (size_t)va.va_data_size; buffer = IOMallocData(length);
			if (!buffer) error = ENOMEM;
			else {
				int resid = 0;
				error = vn_rdwr(UIO_READ, vp, (caddr_t)buffer, (int)length, 0, UIO_SYSSPACE,
				    IO_NOAUTH, vfs_context_ucred(ctx), &resid, vfs_context_proc(ctx));
				if (!error && resid) error = EIO;
			}
		}
	}
	if (vp) vnode_close(vp, FREAD, ctx);
	if (error) { if (buffer) IOFreeData(buffer, length); return error; }
	*data = buffer; *size = length; return 0;
}

/* ---- PAS images (pandora_adsp.c pas_load / mdt_segment over files in memory; WujiGpu.c's carveout stores) ------------------- */

struct elf32_phdr {
	uint32_t p_type, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_flags, p_align;
};
#define MDT_TYPE_MASK    (7u << 24)
#define MDT_TYPE_HASH    (2u << 24)
#define MDT_RELOCATABLE  (1u << 27)

static bool
mdt_loadable(const struct elf32_phdr *p)
{
	return p->p_type == 1 && (p->p_flags & MDT_TYPE_MASK) != MDT_TYPE_HASH && p->p_memsz;
}

/* Segment i: from base.bNN (split images) or from the image itself. The caller frees *owned (size *owned_size) when set. */
static int
mdt_segment(const char *base, const uint8_t *img, size_t img_size, const struct elf32_phdr *p, unsigned i,
    const uint8_t **out, uint8_t **owned, size_t *owned_size)
{
	char name[48];
	*owned = NULL;
	*owned_size = 0;
	if ((uint64_t)p->p_offset + p->p_filesz <= img_size) {
		*out = img + p->p_offset;
		return 0;
	}
	snprintf(name, sizeof(name), "%s.b%02u", base, i);
	int err = fw_read(name, owned, owned_size);
	if (err || *owned_size != p->p_filesz) {
		WUJI_LOG("soccp: %s: %d (%lu bytes, segment wants %u)\n", name, err, (unsigned long)*owned_size, p->p_filesz);
		return err ? err : EINVAL;
	}
	*out = *owned;
	return 0;
}

/* Bytes into the carveout with aligned 32-bit stores only (WujiGpu.c: Device at stage 2, no unaligned access, no DC ZVA). */
static void
carve_store(volatile uint32_t *dst, const uint8_t *src, uint32_t bytes, uint32_t zero_to)
{
	uint32_t w = 0;
	for (; w + 4 <= bytes; w += 4) {
		uint32_t v;
		memcpy(&v, src + w, 4);
		dst[w / 4] = v;
	}
	if (w < bytes) {
		uint32_t v = 0;
		memcpy(&v, src + w, bytes - w);
		dst[w / 4] = v;
		w += 4;
	}
	for (; w < zero_to; w += 4) {
		dst[w / 4] = 0;
	}
}

/*
 * One image: base.mbn (whole) or base.mdt (+ base.bNN): metadata to TrustZone, init, mem setup, segments into the carveout. The
 * carveout is touched only after init_image is accepted (a carveout TrustZone still protects would fault).
 */
static int
pas_load(const char *base, unsigned pas, uint64_t mem_pa, uint64_t mem_size)
{
	char name[48];
	uint8_t *img = NULL;
	size_t size = 0;
	snprintf(name, sizeof(name), "%s.mbn", base);
	int err = fw_read(name, &img, &size);
	if (err == ENOENT) {
		snprintf(name, sizeof(name), "%s.mdt", base);
		err = fw_read(name, &img, &size);
	}
	if (err) {
		WUJI_LOG("soccp: %s: %d\n", name, err);
		return err;
	}
	uint32_t phoff = 0, phnum = 0;
	if (size >= 52) {
		memcpy(&phoff, img + 28, 4);
		phnum = img[44] | (img[45] << 8);
	}
	if (size < 52 || memcmp(img, "\177ELF", 4) || img[4] != 1 || phnum < 2 || phnum > 128 ||
	    phoff + phnum * sizeof(struct elf32_phdr) > size) {
		IOFreeData(img, size);
		return EINVAL;
	}
	const struct elf32_phdr *ph = (const struct elf32_phdr *)(const void *)(img + phoff);
	unsigned hash = 0;
	uint64_t min = ~0ull, max = 0;
	bool reloc = false;
	for (unsigned i = 0; i < phnum; i++) {
		if (!hash && i && (ph[i].p_flags & MDT_TYPE_MASK) == MDT_TYPE_HASH) {
			hash = i;
		}
		if (!mdt_loadable(&ph[i])) {
			continue;
		}
		reloc |= (ph[i].p_flags & MDT_RELOCATABLE) != 0;
		min = MIN(min, (uint64_t)ph[i].p_paddr);
		max = MAX(max, ((uint64_t)ph[i].p_paddr + ph[i].p_memsz + 0xfff) & ~0xfffull);
	}
	uint32_t ehdr_size = ph[0].p_filesz, hash_size = hash ? ph[hash].p_filesz : 0;
	if (!hash || ph[0].p_type == 1 || min == ~0ull || max - min > mem_size || ehdr_size > size) {
		WUJI_LOG("soccp: %s: no hash segment or too big (%#llx-%#llx)\n", name, min, max);
		IOFreeData(img, size);
		return EINVAL;
	}
	WUJI_LOG("soccp: %s: %u segments, hash %u (%u bytes), load %#llx-%#llx%s\n", name, phnum, hash, hash_size, min, max,
	    reloc ? " relocatable" : "");
	/* Metadata (ELF header and program headers, then the hash segment) in plain contiguous memory (pandora, WujiGpu gpu_contig). */
	uint64_t md_size = ((uint64_t)ehdr_size + hash_size + 0xfff) & ~0xfffull, md_pa = 0;
	vm_offset_t md = 0;
	if (kmem_alloc_contig(kernel_map, &md, (vm_size_t)md_size, PAGE_MASK, 0, 0,
	    KMA_DATA | KMA_ZERO | KMA_PERMANENT, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		IOFreeData(img, size);
		return ENOMEM;
	}
	md_pa = ptoa_64(pmap_find_phys(kernel_pmap, (addr64_t)md));
	memcpy((void *)md, img, ehdr_size);
	const uint8_t *seg = NULL;
	uint8_t *owned = NULL;
	size_t owned_size = 0;
	if (ehdr_size + hash_size == size) {
		seg = img + ehdr_size;          /* a split .mdt: the hash right after the headers, whatever its p_offset says */
	} else if ((err = mdt_segment(base, img, size, &ph[hash], hash, &seg, &owned, &owned_size))) {
		IOFreeData(img, size);
		return err;
	}
	memcpy((void *)(md + ehdr_size), seg, hash_size);
	if (owned) IOFreeData(owned, owned_size);
	flush_dcache64((addr64_t)md_pa, (unsigned)md_size, TRUE);
	struct scm_res r;
	scm_smc(SCM_FN(2, 1), SCM_ARGS(2) | (SCM_RW << 6), pas, md_pa, 0, 0, &r);
	WUJI_LOG("soccp: pas %u init_image -> a0 %#llx (%d) a1 %#llx\n", pas, r.a0, (int)(int32_t)r.a0, r.a1);
	if (r.a0 || r.a1) {
		IOFreeData(img, size);
		return EIO;
	}
	if (reloc) {
		scm_smc(SCM_FN(2, 2), SCM_ARGS(3), pas, mem_pa, max - min, 0, &r);
		WUJI_LOG("soccp: pas %u mem_setup %#llx+%#llx -> a0 %#llx a1 %#llx\n", pas, mem_pa, max - min, r.a0, r.a1);
		if (r.a0 || r.a1) {
			IOFreeData(img, size);
			return EIO;
		}
	}
	vm_size_t region = (vm_size_t)((mem_size + 0xfff) & ~0xfffull);
	/* ml_io_map windows are permanent (KMA_PERMANENT): the ml_io_unmap below would panic in vm_map_delete (BootReset.c:62;
	 * the same bug froze apfs-109 in WujiAudioI2c.c). An unmappable window can be taken back. */
	vm_offset_t dev = ml_io_map_unmappable((vm_offset_t)mem_pa, region, VM_WIMG_IO);
	if (!dev) {
		IOFreeData(img, size);
		return ENOMEM;
	}
	uint64_t reloc_base = reloc ? min : mem_pa, total = 0;
	for (unsigned i = 0; i < phnum && !err; i++) {
		if (!mdt_loadable(&ph[i])) {
			continue;
		}
		uint64_t off = (uint64_t)ph[i].p_paddr - reloc_base;
		if ((int64_t)off < 0 || (off & 3) || off + ph[i].p_memsz > mem_size || ph[i].p_filesz > ph[i].p_memsz) {
			err = EINVAL;
			break;
		}
		seg = NULL;
		if (ph[i].p_filesz && (err = mdt_segment(base, img, size, &ph[i], i, &seg, &owned, &owned_size))) {
			break;
		}
		uint32_t end = (uint32_t)MIN((uint64_t)((ph[i].p_memsz + 3) & ~3u), mem_size - off);
		carve_store((volatile uint32_t *)(dev + off), seg, ph[i].p_filesz, end);
		if (owned) IOFreeData(owned, owned_size);
		total += ph[i].p_filesz;
	}
	__asm__ volatile ("dsb sy" ::: "memory");
	ml_io_unmap(dev, region);
	IOFreeData(img, size);
	WUJI_LOG("soccp: %s: %d, %llu bytes at %#llx\n", name, err, total, mem_pa);
	return err;
}

static int
pas_auth(unsigned pas)
{
	struct scm_res r;
	uint64_t t0 = mach_absolute_time(), ns;
	scm_smc(SCM_FN(2, 5), SCM_ARGS(1), pas, 0, 0, 0, &r);
	absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
	WUJI_LOG("soccp: pas %u auth_and_reset -> a0 %#llx a1 %#llx (%llu ms)\n", pas, r.a0, r.a1, ns / 1000000);
	return (r.a0 || r.a1) ? EIO : 0;
}

static void
pas_shutdown(unsigned pas)
{
	struct scm_res r;
	scm_smc(SCM_FN(2, 6), SCM_ARGS(1), pas, 0, 0, 0, &r);
	WUJI_LOG("soccp: pas %u shutdown -> a0 %#llx a1 %#llx\n", pas, r.a0, r.a1);
}

/* ---- the start ------------------------------------------------------------------------------------------------------------ */

/*
 * WujiSoccp.cpp's thread, wuji-battery=3, after our SMP2P item is made and only when the SOCCP does not show ready. 0: the main image
 * was reset (the caller waits up to 5 s for slave-kernel ready, then starts GLINK fresh, without the boot loaders' indices).
 */
int
wuji_soccp_pas_start(void)
{
	struct scm_res r;
	/* The firmware files arrive with the Data volume (the addon), well after this thread starts. */
	for (unsigned s = 0; native_gpu_addon_stage < 1 && s < SO_ADDON_WAIT_S; s++) {
		delay(1000000);
	}
	if (native_gpu_addon_stage < 1) {
		return EAGAIN;
	}
	/* pandora's SCM probe, logged only: is the PAS service there and does it know both ids. */
	scm_smc(SCM_FN(2, 7), SCM_ARGS(1), SO_PAS_MAIN, 0, 0, 0, &r);
	WUJI_LOG("soccp: pas_is_supported(%u) -> a0 %#llx a1 %#llx\n", SO_PAS_MAIN, r.a0, r.a1);
	scm_smc(SCM_FN(2, 7), SCM_ARGS(1), SO_PAS_DTB, 0, 0, 0, &r);
	WUJI_LOG("soccp: pas_is_supported(%#x) -> a0 %#llx a1 %#llx\n", SO_PAS_DTB, r.a0, r.a1);
	/* qcom_pas_load: the DTB image first. */
	int err = pas_load("soccp_dtb", SO_PAS_DTB, SO_DTB_PA, SO_DTB_SIZE);
	if (err) {
		return err;
	}
	unsigned votes = 0;
	PE_parse_boot_argn("wuji-soccp-votes", &votes, sizeof(votes));
	if (votes) {
		so_db = ml_io_map(SO_CMDDB_PA, SO_CMDDB_SIZE);
		so_rsc = ml_io_map(SO_RSC_PA, 0x10000);
		if (so_db && so_rsc) {
			(void)arc_vote("cx.lvl", SO_PROXY_LEVEL);
			(void)arc_vote("mx.lvl", SO_PROXY_LEVEL);
		}
	}
	/* qcom_pas_start: the DTB's reset, then the main image's load and reset. */
	if ((err = pas_auth(SO_PAS_DTB))) {
		return err;
	}
	if ((err = pas_load("soccp", SO_PAS_MAIN, SO_MEM_PA, SO_MEM_SIZE)) || (err = pas_auth(SO_PAS_MAIN))) {
		pas_shutdown(SO_PAS_DTB);
		return err;
	}
	return 0;
}

/* The ready bit did not come (or a fatal one did): qcom_pas_start's unwind, both images shut down. */
void
wuji_soccp_pas_stop(void)
{
	pas_shutdown(SO_PAS_MAIN);
	pas_shutdown(SO_PAS_DTB);
}
