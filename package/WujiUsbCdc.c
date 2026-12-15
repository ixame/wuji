/* SPDX-License-Identifier: MIT
 * wuji USB serial console core: the native XNU backend of QcomXnuUsbDebug (UniXNU-pudding
 * scripts/vendor/qcomusb/kernel/QcomXnuUsbDebug.c, pudding 6571dfc; data-a-live wsl/qcomusb/kernel/QcomXnuUsbDebug.c, from
 * nabu-usb-cdc module/ 627c83a, xiaoleGun/QcomXnuUsbDebug; MIT, see LICENSE.nabu-usb-cdc there). Functions keep the module's
 * names and bodies; each is marked "verbatim" or "from <name>" with what changed. See WujiUsbCdc.h for why it differs at all.
 * No string literals and no allocation here: WujiUsb.cpp logs and allocates.
 */
#include "WujiUsbCdc.h"
#include "WujiUsbDwc3.h"
#include "WujiUsbQualify.h"
#include "WujiUsbBypass.h"

#define WUJI_USB_CONST __attribute__((section("__DATA_CONST,__const")))

/* QcomXnuUsbDebug.c lines 23-38, verbatim (the PHY window and the control channel's CPU dropped). */
#define NATIVE_CONTEXT_BYTES DWC3_CONTEXT_BYTES
#define GCC_BYTES QUD_GCC_BYTES
#define USB_BYTES QUD_DWC3_BYTES
#define PAGE_BYTES 4096u
#define USB_GCTL 0xc110u
#define USB_DCTL 0xc704u
#define USB_DSTS 0xc70cu
#define USB_GHWPARAMS0 0xc140u
#define USB_GUSB2PHYCFG 0xc200u
#define USB_PHY_KEEP_AWAKE_MASK ((1u << 6) | (1u << 8))
#define USB_RUN_STOP (1u << 31)
#define USB_HALTED (1u << 22)
#define USB_HS_PHY_CTRL QUD_QSCRATCH_HS_PHY_CTRL_OFFSET
#define USB_SW_VBUS_MASK QUD_QSCRATCH_VBUS_MASK
#define COUNTER_MAX_FREQUENCY UINT64_C(1000000000)

_Static_assert(WUJI_USB_ARENA_BYTES == DWC3_DMA_BYTES + DWC3_CONTEXT_BYTES, "arena layout");

/* The module's state, without the arrays (they live in the caller's arena) and the private-domain and identity leases. */
static volatile unsigned int usb_busy;
static struct {
    struct qcom_usb_debug_status status;
    uintptr_t gcc_va, usb_va, smmu_va;
    uint8_t *dma_cpu, *context;
    struct dwc3 *core;
    QUSB_BYPASS_LEASE bypass_lease;
    uint64_t deadline;
    unsigned int deadline_active, deadline_expired, core_initialized;
    uint32_t opens, dtr;    /* wuji: port opens (DTR rising edges) and DTR as last set, from core_trace */
} native;

/* verbatim */
static void bytes_zero(void *pointer, size_t bytes)
{
    volatile uint8_t *p = pointer;
    while (bytes--) *p++ = 0;
}
static void bytes_copy(void *to, const void *from, size_t bytes)
{
    volatile uint8_t *d = to;
    const volatile uint8_t *s = from;
    while (bytes--) *d++ = *s++;
}
static uint64_t counter(void)
{
    uint64_t value;
    /* Match XNU nonspeculative_timebase and the hardware-qualified UEFI
     * TimerLib: intervals use CNTVCT with CNTFRQ, not the physical counter. */
    __asm__ volatile("isb\nmrs %0, cntvct_el0" : "=r"(value) :: "memory");
    return value;
}
static void barrier(void *cookie)
{
    (void)cookie;
    __asm__ volatile("dsb sy" ::: "memory");
}
static int deadline_expired(void)
{
    if (native.deadline_active && counter() >= native.deadline) {
        native.deadline_expired = 1;
        return 1;
    }
    return 0;
}
/* from acquire/release: pudding's (any CPU; only WujiUsb.cpp's thread calls in). */
static int acquire(uint64_t *saved_daif)
{
    __asm__ volatile("mrs %0, daif\nmsr daifset, #3" : "=r"(*saved_daif) :: "memory");
    if (__atomic_exchange_n(&usb_busy, 1u, __ATOMIC_ACQUIRE)) {
        __asm__ volatile("msr daif, %0" :: "r"(*saved_daif) : "memory");
        return 0;
    }
    return 1;
}
static void release(uint64_t saved_daif)
{
    __atomic_store_n(&usb_busy, 0u, __ATOMIC_RELEASE);
    __asm__ volatile("msr daif, %0" :: "r"(saved_daif) : "memory");
}
/* verbatim */
static void fail(unsigned int error, int core_result)
{
    native.status.error = error;
    native.status.core_result = core_result;
    native.status.phase = QCOM_USB_DEBUG_REFUSED;
    native.status.dma_lease_active = native.bypass_lease.active;   /* wuji: the bypass lease is the only one */
}
static int in_range(uint64_t address, uint64_t base, uint64_t bytes)
{
    return !(address & 3u) && address >= base && address - base <= bytes - 4;
}
/* from mmio: no PHY window */
static volatile uint32_t *mmio(uint64_t physical)
{
    uintptr_t base = 0;
    uint64_t offset = 0;
    if (in_range(physical, QUSB_GCC_BASE, GCC_BYTES)) {
        base = native.gcc_va; offset = physical - QUSB_GCC_BASE;
    } else if (in_range(physical, QUSB_DWC3_BASE, USB_BYTES)) {
        base = native.usb_va; offset = physical - QUSB_DWC3_BASE;
    } else if (in_range(physical, QUSB_SMMU_BASE, QUSB_SMMU_BYTES)) {
        base = native.smmu_va; offset = physical - QUSB_SMMU_BASE;
    }
    if (!base) {
        native.status.io_failed = 1;
        native.status.error = QCOM_USB_DEBUG_CALLBACK_RANGE_FAILED;
        return 0;
    }
    return (volatile uint32_t *)(base + (uintptr_t)offset);
}
/* verbatim */
static int physical_read(void *cookie, QUSB_U64 address, QUSB_U32 *value)
{
    volatile uint32_t *p;
    (void)cookie;
    if (!value || deadline_expired()) {
        native.status.io_failed = 1;
        return 0;
    }
    p = mmio(address);
    if (!p) return 0;
    barrier(0); *value = *p; barrier(0);
    return 1;
}
/* from physical_write: the SMMU accepts only the bypass lease's planned writes (no private domain, no identity lease). */
static int physical_write(void *cookie, QUSB_U64 address, QUSB_U32 value)
{
    volatile uint32_t *p;
    (void)cookie;
    if (deadline_expired()) { native.status.io_failed = 1; return 0; }
    if (!in_range(address, QUSB_DWC3_BASE, USB_BYTES) &&
        !in_range(address, QUSB_SMMU_BASE, QUSB_SMMU_BYTES)) {
        native.status.io_failed = 1;
        native.status.error = QCOM_USB_DEBUG_CALLBACK_RANGE_FAILED;
        return 0;
    }
    if (in_range(address, QUSB_SMMU_BASE, QUSB_SMMU_BYTES)) {
        QUSB_U32 cr0;
        if (!QcomUsbBypassWriteAllowed(&native.bypass_lease, address, value)) {
            native.status.io_failed = 1;
            native.status.error = QCOM_USB_DEBUG_CALLBACK_RANGE_FAILED;
            return 0;
        }
        if (!physical_read(0, QUSB_SMMU_BASE, &cr0) ||
            (cr0 & 0x409u) != (native.bypass_lease.original_cr0 & 0x409u)) {
            native.status.io_failed = 1;
            native.status.error = QCOM_USB_DEBUG_CALLBACK_RANGE_FAILED;
            return 0;
        }
    }
    p = mmio(address);
    if (!p) return 0;
    barrier(0); *p = value; barrier(0);
    return 1;
}
/* from core_read: no diagnostic reset */
static uint32_t core_read(void *cookie, uint32_t offset)
{
    QUSB_U32 value;
    if (offset >= USB_BYTES || (offset & 3u) ||
        !physical_read(cookie, QUSB_DWC3_BASE + offset, &value)) return UINT32_MAX;
    return value;
}
/* verbatim */
static void core_write(void *cookie, uint32_t offset, uint32_t value)
{
    if (offset >= USB_BYTES || (offset & 3u)) {
        native.status.io_failed = 1;
        native.status.error = QCOM_USB_DEBUG_CALLBACK_RANGE_FAILED;
        return;
    }
    (void)physical_write(cookie, QUSB_DWC3_BASE + offset, value);
}
static void delay_us(void *cookie, uint32_t usec)
{
    uint64_t start, ticks, iterations;
    (void)cookie;
    if (!usec || deadline_expired()) return;
    /* Core and qualification delays are 1us or 1ms; refuse unbounded input. */
    if (usec > 10000u || !native.status.counter_frequency) {
        native.status.io_failed = 1;
        return;
    }
    start = counter();
    ticks = (native.status.counter_frequency * usec + 999999u) / 1000000u;
    iterations = (uint64_t)usec * 1024u + 1024u;
    while (counter() - start < ticks && iterations--) {
        if (deadline_expired()) return;
        __asm__ volatile("yield" ::: "memory");
    }
    if (counter() - start < ticks) native.status.io_failed = 1;
}
static int cache_sync(void *cpu, size_t bytes, enum dwc3_sync_direction direction,
                       const void *arena, size_t arena_bytes)
{
    uintptr_t address = (uintptr_t)cpu, start, end;
    uintptr_t base = (uintptr_t)arena;
    size_t line = (size_t)native.status.cache_line;
    if (!bytes) return 1;
    if (!line || address < base || address - base >= arena_bytes ||
        bytes > arena_bytes - (address - base)) {
        native.status.io_failed = 1;
        native.status.error = QCOM_USB_DEBUG_CALLBACK_RANGE_FAILED;
        return 0;
    }
    start = address & ~(line - 1u);
    end = (address + bytes + line - 1u) & ~(line - 1u);
    for (; start < end; start += line) {
        if (direction == DWC3_TO_DEVICE)
            __asm__ volatile("dc cvac, %0" :: "r"(start) : "memory");
        else
            __asm__ volatile("dc civac, %0" :: "r"(start) : "memory");
    }
    barrier(0);
    return 1;
}
/* from dma_sync: the arena is the caller's, no diagnostic resets */
static void dma_sync(void *cookie, void *cpu, size_t bytes,
                     enum dwc3_sync_direction direction)
{
    (void)cookie;
    (void)cache_sync(cpu, bytes, direction, native.dma_cpu, DWC3_DMA_BYTES);
}
/* from core_trace, plus wuji's port-open count. The core traces every SET_CONTROL_LINE_STATE as READY (b = the new DTR,
 * WujiUsbDwc3.c setup_request), every device event as DEVICE_EVENT (a = the event: 0 disconnect, 1 bus reset, which clear DTR
 * in device_event) and every request as SETUP (a = bmRequestType << 24 | bRequest << 16 | wValue: 00 09 is SET_CONFIGURATION,
 * which clears DTR in set_configuration). Only the core calls it (dwc3_init, dwc3_poll), inside the guard. */
static void core_trace(void *cookie, enum dwc3_trace event, uint32_t a, uint32_t b)
{
    (void)cookie;
    native.status.last_trace = (uint32_t)event;
    native.status.trace_a = a; native.status.trace_b = b;
    native.status.traces++;
    if (event == DWC3_TRACE_READY) {
        if (b && !native.dtr) __atomic_store_n(&native.opens, native.opens + 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&native.dtr, b ? 1u : 0u, __ATOMIC_RELAXED);
    } else if ((event == DWC3_TRACE_DEVICE_EVENT && a <= 1u) ||
               (event == DWC3_TRACE_SETUP && (a >> 16) == 0x0009u && (a & 0xffffu) <= 1u && b == 0u)) {
        /* SET_CONFIGURATION exactly as setup_request accepts it (wValue <= 1, wIndex 0, wLength 0); a stalled one keeps DTR */
        __atomic_store_n(&native.dtr, 0u, __ATOMIC_RELAXED);
    }
}
static int halt_inherited(void)
{
    QUSB_U32 control, status;
    unsigned int i;
    if (!physical_read(0, QUSB_DWC3_BASE + USB_DCTL, &control) ||
        !physical_write(0, QUSB_DWC3_BASE + USB_DCTL, control & ~USB_RUN_STOP)) return 0;
    for (i = 0; i < 10000u; i++) {
        if (!physical_read(0, QUSB_DWC3_BASE + USB_DCTL, &control) ||
            !physical_read(0, QUSB_DWC3_BASE + USB_DSTS, &status)) return 0;
        if (!(control & USB_RUN_STOP) && (status & USB_HALTED)) return 1;
        delay_us(0, 1);
    }
    return 0;
}
static int restore_bypass(void)
{
    QUSB_RESULT result;
    if (!native.bypass_lease.active) return 1;
    if (!halt_inherited()) return 0;
    result = QcomUsbBypassRestore(physical_read, physical_write, barrier, 0, &native.bypass_lease);
    native.status.restore_result = (uint32_t)result;
    native.status.dma_lease_active = native.bypass_lease.active;
    return result == QusbQualified;
}
static void capture_bypass_status(QUSB_RESULT result)
{
    native.status.domain_result = (uint32_t)result;
    native.status.domain_stage = native.bypass_lease.phase;
    native.status.domain_slot = native.bypass_lease.slot;
    native.status.domain_bank = native.bypass_lease.bank;
    native.status.domain_asid = native.bypass_lease.original_cr0;
    native.status.domain_last_address = native.bypass_lease.original_smr;
    native.status.domain_last_expected = native.bypass_lease.original_s2cr;
    native.status.domain_last_readback = native.bypass_lease.readback;
    native.status.dma_lease_active = native.bypass_lease.active;
}
static int acquire_vbus(void)
{
    QUSB_U32 saved, check;
    if (!halt_inherited() ||
        !physical_read(0, QUSB_DWC3_BASE + USB_HS_PHY_CTRL, &saved)) return 0;
    native.status.vbus_saved = saved;
    if ((saved & USB_SW_VBUS_MASK) == USB_SW_VBUS_MASK) return 1;
    /* The pinned dwc3-msm-core.c uses QSCRATCH software session-valid/VBUS.
     * Mark ownership before a write because even a failed readback can leave
     * a side effect. Only these two bits will be restored after a proven halt. */
    native.status.vbus_owned = 1;
    if (!physical_write(0, QUSB_DWC3_BASE + USB_HS_PHY_CTRL, saved | USB_SW_VBUS_MASK) ||
        !physical_read(0, QUSB_DWC3_BASE + USB_HS_PHY_CTRL, &check)) return 0;
    return (check & USB_SW_VBUS_MASK) == USB_SW_VBUS_MASK;
}
static int restore_vbus(void)
{
    QUSB_U32 current, wanted, check;
    if (!native.status.vbus_owned) return 1;
    if (!halt_inherited() ||
        !physical_read(0, QUSB_DWC3_BASE + USB_HS_PHY_CTRL, &current)) return 0;
    /* Preserve all unrelated bits. If our failed set never took effect, the
     * original selected bits already prove no restoration write is needed. */
    if ((current & USB_SW_VBUS_MASK) == (native.status.vbus_saved & USB_SW_VBUS_MASK)) {
        native.status.vbus_owned = 0;
        return 1;
    }
    if ((current & USB_SW_VBUS_MASK) != USB_SW_VBUS_MASK) return 0;
    wanted = (current & ~USB_SW_VBUS_MASK) | (native.status.vbus_saved & USB_SW_VBUS_MASK);
    if (!physical_write(0, QUSB_DWC3_BASE + USB_HS_PHY_CTRL, wanted) ||
        !physical_read(0, QUSB_DWC3_BASE + USB_HS_PHY_CTRL, &check) ||
        (check & USB_SW_VBUS_MASK) != (wanted & USB_SW_VBUS_MASK)) return 0;
    native.status.vbus_owned = 0;
    return 1;
}
static int phy_core_halted(void)
{
    QUSB_U32 control, status;
    return physical_read(0, QUSB_DWC3_BASE + USB_DCTL, &control) &&
           physical_read(0, QUSB_DWC3_BASE + USB_DSTS, &status) &&
           !(control & USB_RUN_STOP) && (status & USB_HALTED);
}
static int acquire_phy(void)
{
    QUSB_U32 current, check;
    if (native.status.phy_owned || !phy_core_halted() ||
        !physical_read(0, QUSB_DWC3_BASE + USB_GUSB2PHYCFG, &current)) return 0;
    native.status.phy_saved = current & USB_PHY_KEEP_AWAKE_MASK;
    native.status.phy_applied = native.status.phy_restoring = 0;
    /* DT dis_u2_susphy requires bit6 clear. Holding bit8 clear is this
     * HS-only, non-LPM polling diagnostic's keep-awake policy. Save only the
     * selected controls and record a possible side effect before writing. */
    native.status.phy_owned = 1;
    if (!physical_write(0, QUSB_DWC3_BASE + USB_GUSB2PHYCFG,
                         current & ~USB_PHY_KEEP_AWAKE_MASK) ||
        !physical_read(0, QUSB_DWC3_BASE + USB_GUSB2PHYCFG, &check) ||
        (check & USB_PHY_KEEP_AWAKE_MASK)) return 0;
    native.status.phy_applied = 1;
    return 1;
}
/* from restore_phy: no private-domain lease to wait for */
static int restore_phy(void)
{
    QUSB_U32 current, selected, wanted, check;
    if (!native.status.phy_owned) return 1;
    if (native.status.stop_failed || native.status.vbus_owned ||
        !phy_core_halted() ||
        !physical_read(0, QUSB_DWC3_BASE + USB_GUSB2PHYCFG, &current)) return 0;
    selected = current & USB_PHY_KEEP_AWAKE_MASK;
    if ((!native.status.phy_applied || native.status.phy_restoring) &&
        selected == native.status.phy_saved) {
        /* Failed acquire never changed the controls, or a prior restore
         * write completed despite its callback/readback failing. */
        native.status.phy_owned = native.status.phy_applied = native.status.phy_restoring = 0;
        return 1;
    }
    if (selected) return 0; /* Unexpected owner changed our active lease. */
    wanted = (current & ~USB_PHY_KEEP_AWAKE_MASK) | native.status.phy_saved;
    native.status.phy_restoring = 1;
    if (!physical_write(0, QUSB_DWC3_BASE + USB_GUSB2PHYCFG, wanted) ||
        !physical_read(0, QUSB_DWC3_BASE + USB_GUSB2PHYCFG, &check) ||
        (check & USB_PHY_KEEP_AWAKE_MASK) != native.status.phy_saved) return 0;
    native.status.phy_owned = native.status.phy_applied = native.status.phy_restoring = 0;
    return 1;
}
/* from restore_after_failure: the bypass lease only */
static int restore_after_failure(void)
{
    /* A failed stop must retain both leases and all static DMA buffers.
     * Never change VBUS or SMMU merely because another status bit looked idle. */
    if (native.status.stop_failed) return 0;
    if ((native.core_initialized && dwc3_stop(native.core)) || !halt_inherited()) {
        native.status.stop_failed = 1; return 0;
    }
    if (!restore_vbus() || !restore_bypass() || !restore_phy()) return 0;
    return 1;
}
/* verbatim */
static int dma_addressable(uint64_t physical, size_t bytes, uint32_t width)
{
    uint64_t last;
    if (!bytes || width < 32u || width > 64u || physical > UINT64_MAX - (bytes - 1u)) return 0;
    last = physical + bytes - 1u;
    return width == 64u || (last >> width) == 0;
}

/* wuji: the USB identity strings out of the full __TEXT (QcomXnuUsbDebug.c qcom_usb_debug_init's identity). */
static const char id_manufacturer[] WUJI_USB_CONST = "UniXNU";
static const char id_product[] WUJI_USB_CONST = QUD_USB_PRODUCT;
static const char id_serial[] WUJI_USB_CONST = QUD_USB_SERIAL;

/* from qcom_usb_debug_init: qcom_usb_debug_map's windows and validate_static_pages' arena come from the caller; the
 * QUD_DMA_PREFER_IDENTITY && QUD_DMA_BYPASS_BANK branch is the only DMA route (WujiUsbSoc.h); no diagnostics, prepare stage or
 * enumeration wait (QUD_INIT_ENUM_WAIT_MS is 0). The order of checks and their failure codes are the module's. */
int wuji_usb_cdc_init(const struct wuji_usb_cdc_platform *wp)
{
    uint64_t flags, frequency, ctr;
    uint64_t dma_device;
    int ret = 0;
    QUSB_RESULT result;
    QUSB_INHERITED inherited;
    struct dwc3_platform platform;
    struct dwc3_identity identity;
    if (!wp) return 0;
    if (!acquire(&flags)) return 0;
    if (native.status.phase != QCOM_USB_DEBUG_NOT_INITIALIZED) {
        ret = native.status.phase == QCOM_USB_DEBUG_ACTIVE; goto out;
    }
    native.status.phase = QCOM_USB_DEBUG_PREPARING;
    if (dwc3_context_bytes() > NATIVE_CONTEXT_BYTES) {
        fail(QCOM_USB_DEBUG_CONTEXT_TOO_SMALL, 0); goto out;
    }
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));
    if (frequency < 1000u || frequency > COUNTER_MAX_FREQUENCY) {
        fail(QCOM_USB_DEBUG_BAD_COUNTER, 0); goto out;
    }
    native.status.counter_frequency = frequency;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    native.status.cache_line = UINT64_C(4) << ((ctr >> 16) & 15u);
    if (native.status.cache_line > 64u || native.status.cache_line < 16u) {
        fail(QCOM_USB_DEBUG_CACHE_GRANULE_UNSUPPORTED, 0); goto out;
    }
    /* wuji: validate_static_pages -> the caller's contiguous arena (page aligned, CPU and device address). */
    if (!wp->arena || ((uintptr_t)wp->arena & (PAGE_BYTES - 1u)) || !wp->arena_pa ||
        (wp->arena_pa & (PAGE_BYTES - 1u))) {
        fail(QCOM_USB_DEBUG_DMA_NOT_CONTIGUOUS, 0); goto out;
    }
    native.dma_cpu = (uint8_t *)wp->arena;
    native.context = native.dma_cpu + DWC3_DMA_BYTES;
    native.status.dma_pa = wp->arena_pa;
    native.status.dma_iova = QUD_DMA_IOVA;
    native.gcc_va = wp->gcc_va; native.usb_va = wp->usb_va; native.smmu_va = wp->smmu_va;
    if (!native.gcc_va || !native.usb_va || !native.smmu_va) {
        fail(QCOM_USB_DEBUG_MAP_FAILED, 0); goto out;
    }
    result = QcomUsbInspectInherited(physical_read, 0, &inherited);
    native.status.qcom_result = (uint32_t)result;
    if (result != QusbQualified) {
        /* In particular do not wake a clock-gated old DMA engine: the native
         * kernel cannot prove ABL's original DMA buffers are still retained. */
        fail(QCOM_USB_DEBUG_INHERITED_STATE_REFUSED, 0); goto out;
    }
    /* GDSCR HW_CONTROL is bit1; CFG_GDSCR.POWER_UP_COMPLETE is a separate
     * register's bit16, already checked by QcomUsbInspectInherited. */
    if (inherited.gcc_gdscr & 3u) {
        fail(QCOM_USB_DEBUG_UNSTABLE_POWER_STATE, 0); goto out;
    }
    if (((inherited.gctl >> 12) & 3u) != 2u) {
        fail(QCOM_USB_DEBUG_CORE_NOT_DEVICE, 0); goto out;
    }
    {
        QUSB_U32 hwparams0;
        if (!physical_read(0, QUSB_DWC3_BASE + USB_GHWPARAMS0, &hwparams0)) {
            fail(QCOM_USB_DEBUG_DMA_WIDTH_UNSUPPORTED, 0); goto out;
        }
        native.status.hwparams0 = hwparams0;
        native.status.dma_address_width = (hwparams0 >> 24) & 0xffu;
    }
    if (!halt_inherited()) { fail(QCOM_USB_DEBUG_HALT_TIMEOUT, 0); goto out; }
    {
        QUSB_RESULT dma_result;
        /* This firmware rejects a TYPE=BYPASS S2CR (it reads back as
         * FAULT), so route the stream at a pass-through context bank the
         * way the board's own UFS takeover does: SCTLR=0,
         * CBAR=S1_TRANS_S2_BYPASS, CBA2R.VA64=1, selected by an ordinary
         * TYPE=TRANSLATE S2CR. Reads of these registers do not return the
         * written value, so the verdict is left to real DMA traffic. */
        native.status.dma_mode = QCOM_USB_DEBUG_DMA_BYPASS_BANK;
        dma_result = QcomUsbBypassPlan(physical_read, 0, native.status.dma_pa,
                                       (QUSB_U32)DWC3_DMA_BYTES, &native.bypass_lease);
        if (dma_result == QusbQualified)
            dma_result = QcomUsbBypassEnter(physical_read, physical_write, barrier, 0,
                                            &native.bypass_lease);
        capture_bypass_status(dma_result);
        if (dma_result != QusbQualified || native.status.io_failed) {
            fail(QCOM_USB_DEBUG_DMA_REFUSED, 0); (void)restore_bypass(); goto out;
        }
        if (!dma_addressable(native.status.dma_pa, DWC3_DMA_BYTES, native.status.dma_address_width)) {
            fail(QCOM_USB_DEBUG_DMA_WIDTH_UNSUPPORTED, 0); (void)restore_bypass(); goto out;
        }
        dma_device = native.status.dma_pa;
    }
    if (!acquire_phy()) {
        fail(QCOM_USB_DEBUG_PHY_LEASE_FAILED, 0); (void)restore_after_failure(); goto out;
    }
    if (!acquire_vbus()) {
        fail(QCOM_USB_DEBUG_VBUS_FAILED, 0); (void)restore_after_failure(); goto out;
    }
    bytes_zero(&platform, sizeof(platform));
    platform.read32 = core_read; platform.write32 = core_write;
    platform.delay_us = delay_us; platform.dma_sync = dma_sync;
    platform.barrier = barrier; platform.trace = core_trace;
    identity.vid = QUD_USB_VID; identity.pid = QUD_USB_PID;
    identity.manufacturer = id_manufacturer; identity.product = id_product; identity.serial = id_serial;
    native.core = (struct dwc3 *)(void *)native.context;
    ret = dwc3_init(native.context, NATIVE_CONTEXT_BYTES, &platform, &identity, native.dma_cpu,
                    dma_device, DWC3_DMA_BYTES);
    if (ret || native.status.io_failed) {
        fail(QCOM_USB_DEBUG_CORE_INIT_FAILED, ret); (void)restore_after_failure(); ret = 0; goto out;
    }
    native.core_initialized = 1;
    ret = dwc3_start(native.core);
    if (ret || native.status.io_failed) {
        fail(QCOM_USB_DEBUG_CORE_START_FAILED, ret);
        (void)restore_after_failure(); ret = 0; goto out;
    }
    native.status.phase = QCOM_USB_DEBUG_ACTIVE;
    ret = 1;
out:
    release(flags);
    return ret;
}

/* from poll_owned: the backlog is drained by wuji_usb_cdc_service before it, and the status is taken on demand. */
static int poll_owned(void)
{
    int ret;
    if (native.status.phase != QCOM_USB_DEBUG_ACTIVE) return 0;
    ret = dwc3_poll(native.core, 64);
    native.status.poll_calls++;
    native.status.last_poll_events = ret < 0 ? 0u : (uint32_t)ret;
    if (ret < 0 || native.status.io_failed) {
        native.status.core_result = ret;
        native.status.error = native.deadline_active && native.deadline_expired ? QCOM_USB_DEBUG_DEADLINE_EXPIRED :
                                                      QCOM_USB_DEBUG_CORE_POLL_FAILED;
        native.status.phase = QCOM_USB_DEBUG_IO_FAILED;
        return 0;
    }
    return 1;
}

/* wuji: the module's backlog_drain_owned + qcom_usb_debug_poll in one guarded pass, with wuji's console ring as the backlog (as
 * data-a-live wsl/pandora_usb.c pu_serial feeds sweet_log_copy's bytes to qcom_usb_debug_write before qcom_usb_debug_poll). The
 * transmit ring takes what fits; the rest waits in the console ring for the next pass, so nothing is copied twice. */
int wuji_usb_cdc_service(const char *ring, uint64_t ring_bytes, uint64_t *pos, uint64_t end)
{
    uint64_t flags;
    int ret;
    if (native.status.phase != QCOM_USB_DEBUG_ACTIVE) return -1;
    if (!acquire(&flags)) return 0;    /* wuji: busy is not a failure; the caller passes again */
    /* wuji: only into an open port. The host's CDC driver discards what arrives while no program holds the tty (macOS: stty -f
     * opens and closes it), so bytes queued then were lost; they stay in the console ring until the open (WujiUsb.cpp serve). */
    if (ring && ring_bytes && pos && *pos < end && dwc3_ready(native.core)) {
        size_t room = DWC3_TX_BYTES - dwc3_queued(native.core);
        while (room && *pos < end) {
            const uint64_t at = *pos % ring_bytes;
            uint64_t n = end - *pos;
            size_t took;
            if (n > ring_bytes - at) n = ring_bytes - at;
            if (n > room) n = room;
            took = dwc3_queue(native.core, ring + at, (size_t)n);
            *pos += took;
            room -= took;
            if (took < n) break;
        }
    }
    ret = poll_owned() ? (int)native.status.last_poll_events : -1;
    release(flags);
    return ret;
}
/* from qcom_usb_debug_write: straight into the transmit ring (no separate backlog), only into an open port and only what fits
 * (the caller keeps the rest: dwc3_queue would count it as dropped). */
size_t wuji_usb_cdc_write(const void *bytes, size_t count)
{
    uint64_t flags;
    size_t accepted = 0, room;
    if (!bytes || !count || native.status.phase != QCOM_USB_DEBUG_ACTIVE || !acquire(&flags)) return 0;
    if (native.status.phase == QCOM_USB_DEBUG_ACTIVE && dwc3_ready(native.core)) {
        room = DWC3_TX_BYTES - dwc3_queued(native.core);
        accepted = dwc3_queue(native.core, bytes, count < room ? count : room);
    }
    release(flags);
    return accepted;
}
uint32_t wuji_usb_cdc_opens(uint32_t *dtr)
{
    if (dtr) *dtr = __atomic_load_n(&native.dtr, __ATOMIC_RELAXED);
    return __atomic_load_n(&native.opens, __ATOMIC_ACQUIRE);
}
/* from qcom_usb_debug_stop: the bypass lease only */
int wuji_usb_cdc_stop(void)
{
    uint64_t flags;
    int ret = 0;
    if (native.status.phase != QCOM_USB_DEBUG_ACTIVE && native.status.phase != QCOM_USB_DEBUG_IO_FAILED &&
        !native.bypass_lease.active && !native.status.vbus_owned && !native.status.phy_owned) return 0;
    if (native.status.stop_failed) return 0;
    if (!acquire(&flags)) return 0;
    native.deadline_active = 0;
    if ((native.core_initialized && dwc3_stop(native.core)) ||
        (!native.core_initialized && !halt_inherited())) {
        native.status.stop_failed = 1;
        fail(QCOM_USB_DEBUG_HALT_TIMEOUT, 0); goto out;
    }
    if (!restore_vbus() || !restore_bypass() || !restore_phy()) { fail(QCOM_USB_DEBUG_RESTORE_FAILED, 0); goto out; }
    native.status.phase = QCOM_USB_DEBUG_STOPPED; ret = 1;
out:
    release(flags); return ret;
}
/* from qcom_usb_debug_get_status / buffer_status_owned: the transport counters only */
void wuji_usb_cdc_get_status(struct qcom_usb_debug_status *status)
{
    uint64_t flags;
    if (!status || !acquire(&flags)) return;
    native.status.transport_pending = native.core_initialized ? dwc3_queued(native.core) : 0;
    native.status.dropped = native.core_initialized ? dwc3_dropped(native.core) : 0;
    native.status.rx_pending = native.core_initialized ? (uint32_t)dwc3_rx_pending(native.core) : 0;
    native.status.rx_overflow = native.core_initialized ? dwc3_rx_overflow(native.core) : 0;
    native.status.rx_generation = native.core_initialized ? dwc3_rx_generation(native.core) : 0;
    bytes_copy(status, &native.status, sizeof(*status));
    release(flags);
}
void wuji_usb_cdc_get_link(struct wuji_usb_cdc_link *link)
{
    uint64_t flags;
    struct dwc3_snapshot s;
    if (!link) return;
    bytes_zero(link, sizeof(*link));
    if (!native.core_initialized || !acquire(&flags)) return;
    if (native.status.phase == QCOM_USB_DEBUG_ACTIVE) {
        dwc3_snapshot(native.core, &s);
        link->ready = (uint32_t)dwc3_ready(native.core);
        link->configured = s.configured; link->dtr = s.dtr; link->queued = s.queued;
        link->events = s.events; link->commands = s.commands; link->last_event = s.last_event;
        link->failed = s.failed;
        link->opens = native.opens;
    }
    release(flags);
}
