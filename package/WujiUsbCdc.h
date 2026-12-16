/* SPDX-License-Identifier: MIT
 * wuji USB serial console core (WujiUsbCdc.c): the native XNU backend of QcomXnuUsbDebug, UniXNU-pudding
 * scripts/vendor/qcomusb/kernel/QcomXnuUsbDebug.c (pudding 6571dfc; data-a-live wsl/qcomusb/kernel/QcomXnuUsbDebug.c), cut to
 * the path wuji takes (inherited device role, pass-through SMMU bank, polled from a thread) and fed from wuji's console ring.
 * The phase/error/DMA-mode enums and the status record are QcomXnuUsbDebug.h's (include/QcomXnuUsbDebug.h lines 8-95), verbatim.
 * Differences from the module, all because of wuji's kernel (package/WujiLog.h, the task's constraints):
 *  - no static DMA arena, page tables, DWC3 context or 4 MiB backlog: the caller (WujiUsb.cpp) hands in one physically
 *    contiguous IOBufferMemoryDescriptor (DMA arena + context) and its physical address, and the register windows it mapped;
 *  - the backlog is wuji's own 1 MiB console ring (osfmk/console/serial_console.c wuji_log_ring), read by wuji_usb_cdc_service;
 *  - no diagnostics resets, prepare stage, private translated domain, identity lease, control channel or screenshot.
 */
#ifndef WUJI_USB_CDC_H
#define WUJI_USB_CDC_H
#include <stddef.h>
#include <stdint.h>

/* ---- QcomXnuUsbDebug.h (pudding scripts/vendor/qcomusb/include/QcomXnuUsbDebug.h), verbatim ---- */
enum qcom_usb_debug_phase {
    QCOM_USB_DEBUG_NOT_INITIALIZED,
    QCOM_USB_DEBUG_DISABLED,
    QCOM_USB_DEBUG_PREPARING,
    QCOM_USB_DEBUG_ACTIVE,
    QCOM_USB_DEBUG_STOPPED,
    QCOM_USB_DEBUG_REFUSED,
    QCOM_USB_DEBUG_IO_FAILED
};

enum qcom_usb_debug_error {
    QCOM_USB_DEBUG_OK,
    QCOM_USB_DEBUG_CONTEXT_TOO_SMALL,
    QCOM_USB_DEBUG_BAD_COUNTER,
    QCOM_USB_DEBUG_CACHE_GRANULE_UNSUPPORTED,
    QCOM_USB_DEBUG_DMA_NOT_CONTIGUOUS,
    QCOM_USB_DEBUG_MAP_FAILED,
    QCOM_USB_DEBUG_INHERITED_STATE_REFUSED,
    QCOM_USB_DEBUG_UNSTABLE_POWER_STATE,
    QCOM_USB_DEBUG_CORE_NOT_DEVICE,
    QCOM_USB_DEBUG_HALT_TIMEOUT,
    QCOM_USB_DEBUG_DMA_REFUSED,
    QCOM_USB_DEBUG_CORE_INIT_FAILED,
    QCOM_USB_DEBUG_CORE_START_FAILED,
    QCOM_USB_DEBUG_CORE_POLL_FAILED,
    QCOM_USB_DEBUG_DEADLINE_EXPIRED,
    QCOM_USB_DEBUG_CALLBACK_RANGE_FAILED,
    QCOM_USB_DEBUG_RESTORE_FAILED,
    QCOM_USB_DEBUG_VBUS_FAILED,
    QCOM_USB_DEBUG_DMA_WIDTH_UNSUPPORTED,
    QCOM_USB_DEBUG_TABLES_NOT_CONTIGUOUS,
    QCOM_USB_DEBUG_DOMAIN_STATE_INVALID,
    QCOM_USB_DEBUG_ACQUIRE_REFUSED,
    QCOM_USB_DEBUG_PHY_LEASE_FAILED,
    QCOM_USB_DEBUG_PREPARE_FAILED
};

enum qcom_usb_debug_dma_mode {
    QCOM_USB_DEBUG_DMA_NONE = 0,
    QCOM_USB_DEBUG_DMA_PRIVATE_TRANSLATED = 16,
    QCOM_USB_DEBUG_DMA_INHERITED_IDENTITY = 17,
    QCOM_USB_DEBUG_DMA_BYPASS_BANK = 18
};

typedef struct qcom_usb_debug_status {
    uint32_t phase, error;
    int32_t core_result;
    uint32_t qcom_result, restore_result, dma_mode, dma_lease_active;
    uint32_t vbus_owned, vbus_saved;
    uint32_t phy_owned, phy_saved, phy_applied, phy_restoring, stop_failed;
    uint32_t dma_address_width, hwparams0;
    uint32_t last_trace, trace_a, trace_b, traces;
    uint32_t poll_calls, last_poll_events, io_failed;
    uint64_t dma_pa, counter_frequency, cache_line, dropped;
    uint32_t domain_result, domain_stage, domain_bank, domain_slot, domain_asid;
    uint64_t tables_pa, dma_iova, domain_last_address, domain_last_expected, domain_last_readback;
    uint32_t diag_enabled, diag_checkpoint;
    uint64_t buffer_capacity, buffer_pending, buffer_high_water, buffer_accepted;
    uint64_t buffer_overflow, buffer_contended, buffer_replayed, transport_pending;
    uint64_t rx_overflow, control_replies;
    uint32_t rx_pending, rx_generation;
    uint32_t control_enabled, control_hook_owned, control_reboot_state, control_rejected;
    /* qcom-usb-prepare=1 only: how far the device-mode bring-up got. */
    uint32_t prepare_result, prepare_stage, prepare_readback;
} qcom_usb_debug_status;
/* ---- end of the QcomXnuUsbDebug.h copy ---- */

/* What WujiUsb.cpp mapped and allocated: the three register windows at the profile's bases and sizes (WujiUsbSoc.h), and one
 * physically contiguous, cacheable buffer of WUJI_USB_ARENA_BYTES: the DWC3 DMA arena first (DWC3_DMA_BYTES, device address
 * dma_pa), then the core's context (DWC3_CONTEXT_BYTES, CPU only). */
#define WUJI_USB_ARENA_BYTES (32768u + 20480u)
struct wuji_usb_cdc_platform {
    uintptr_t gcc_va, usb_va, smmu_va;
    void *arena;
    uint64_t arena_pa;
};

/* For the log: whether the host configured the device and opened the port (DTR), and the core's own counters (dwc3_snapshot,
 * which also reads a few DWC3 registers, inside the guard). */
struct wuji_usb_cdc_link {
    uint32_t ready, configured, dtr, queued, events, commands, last_event, opens;
    int32_t failed;
};

#ifdef __cplusplus
extern "C" {
#endif
/* Once, from a thread with interrupts enabled. The windows must stay mapped and the arena wired for good (the DMA arena is never
 * released: a failed stop may leave the core able to write it). Returns 1 when the core runs in device mode with the run bit set;
 * enumeration completes in wuji_usb_cdc_service. */
int wuji_usb_cdc_init(const struct wuji_usb_cdc_platform *platform);
/* One pass: while the port is open (configured, DTR set: dwc3_ready), queue the console ring's bytes [*pos, end) the transmit
 * ring has room for (ring_bytes is the ring's size, a power of two; a byte n of the stream is at ring[n % ring_bytes]); then
 * serve up to 64 controller events. Advances *pos by what was queued: with the port closed nothing is queued and *pos stays, so
 * bytes are never handed to a host that throws them away. Returns the number of events served, 0 when another caller holds the
 * core this instant, or -1 once the core has failed or is not active. Interrupts are masked inside. */
int wuji_usb_cdc_service(const char *ring, uint64_t ring_bytes, uint64_t *pos, uint64_t end);
/* Queue bytes for the host (a marker line), only while the port is open and only what fits now; returns how many were taken
 * (the caller sends the rest later: nothing is counted as dropped). */
size_t wuji_usb_cdc_write(const void *bytes, size_t count);
/* How many times the host has opened the port: rising edges of DTR in SET_CONTROL_LINE_STATE, counted inside the core's
 * event handling (so a close and reopen within one pass still counts). A bus reset, a disconnect or SET_CONFIGURATION clears
 * DTR without a request; the next DTR request then counts again. *dtr (if not null): DTR as the host last set it. Lock free. */
uint32_t wuji_usb_cdc_opens(uint32_t *dtr);
/* Halt the core and give back what was changed (QSCRATCH VBUS bits, GUSB2PHYCFG suspend bits, the SMMU lease if any). */
int wuji_usb_cdc_stop(void);
void wuji_usb_cdc_get_status(struct qcom_usb_debug_status *status);
void wuji_usb_cdc_get_link(struct wuji_usb_cdc_link *link);
#ifdef __cplusplus
}
#endif
#endif
