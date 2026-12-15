// Weak defaults for what UniXNU-sheng's storage and log sources (SourceStorage.cpp, BootLog.c, BootDiagExport.c,
// BootUiTraceProbe.c, NativeRamBlock.cpp) read from sheng's other components and kernel patches (Adreno, touch, CPU idle
// and frequency, video, Wi-Fi). wuji has none of them. The kernel link cannot leave a weak import undefined, so, as
// build-sheng-source-storage.py does for BootLog.c's single-line imports, each gets a zero definition here: data reads as
// zero and functions report absence, so the rows that name them stay empty. A real definition, if one is ever linked,
// wins. scripts/build-wuji-source-storage.py compiles this file into the storage archive.
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define WEAK __attribute__((weak, visibility("hidden")))

// BootLog.c
WEAK uint64_t cs_native4k_digest_wall[2], cs_native4k_digest_cpu[2], cs_native4k_digest_bytes[2];
WEAK uint64_t cs_native4k_chunk_ticks, cs_native4k_record_ticks;
WEAK volatile uint32_t sheng_idle_sigp_cleared, sheng_idle_sigp_refused, sheng_idle_enter[8], sheng_idle_disallowed[8];
WEAK volatile uint32_t vt_host_sessions, vt_host_frames_in, vt_host_frames_out, vt_host_frames_dropped, vt_host_errors,
    vt_host_error_stage;
WEAK volatile uint32_t vt_paravirt_stage, vt_paravirt_opens, vt_paravirt_messages, vt_paravirt_refused;

// NativeHidInput.cpp (ShengHidInput, linked by build-wuji-legacy-display-27.py for the buttons): the touch contacts
// UniXNU-sheng's TouchProbe.cpp publishes. wuji has no touch driver yet, so no contact is ever reported.
WEAK volatile uint32_t native_touch_seq, native_touch_count, native_touch_hid_reports;
WEAK volatile int native_touch_xs[12], native_touch_ys[12], native_touch_ids[12];
// Its weak import of the touch sink: arm64e ld64 needs a concrete target for the signed pointer, and with no touch
// driver the sink is never called.
WEAK void
native_touch_set_sink(void (*sink)(void *), void *context)
{
	(void)sink; (void)context;
}

// BootDiagExport.c
struct bo_trace;
struct cpufreq_rec;
struct touch_trace_row;
WEAK void (*native_adreno_bo_hook)(const struct bo_trace *);
WEAK volatile uint64_t (*native_adreno_tl)[8];
WEAK volatile uint32_t native_adreno_tl_cap, native_cpufreq_count, native_touch_report_count, native_vmm_hide_hits;
WEAK struct cpufreq_rec *native_cpufreq_ring;
WEAK volatile uint64_t *native_touch_report_ring;

WEAK uint32_t
native_gpu_trace_snapshot(void *buffer, uint32_t bytes)
{
	(void)buffer; (void)bytes;
	return 0;
}

WEAK int
nw_awdl_diag_rxcfg(int set, int value)
{
	(void)set; (void)value;
	return -1;
}

WEAK size_t
sheng_cpufreq_lut_snapshot_copy(void *buffer, size_t bytes)
{
	(void)buffer; (void)bytes;
	return 0;
}

WEAK size_t
sheng_cpufreq_snapshot_text(char *buffer, size_t bytes)
{
	(void)buffer; (void)bytes;
	return 0;
}

WEAK const struct touch_trace_row *
sheng_touch_trace_freeze(uint32_t *count)
{
	if (count) {
		*count = 0;
	}
	return NULL;
}

// BootUiTraceProbe.c
struct arm_saved_state;
WEAK bool (*sheng_pmu_fixup)(struct arm_saved_state *);

WEAK uint64_t
native_gpu_role_thread(uint32_t pid, uint32_t role)
{
	(void)pid; (void)role;
	return 0;
}

// NativeRamBlock.cpp: the kernel's release of loader memory (payload-addon-release.patch, macOS profile only).
WEAK bool
ml_static_mfree_prepare(unsigned long address, unsigned long size)
{
	(void)address; (void)size;
	return false;
}

// BootLatencyTrace.c: hooks that sheng's kernel patches call into the trace (wuji's kernel never calls them).
WEAK void (*sheng_sb_wait_hook)(unsigned, uint64_t, unsigned, int, uint32_t);
WEAK uint64_t sheng_sb_wait_tid;
WEAK void (*sheng_unnest_hook)(uint64_t, uint64_t);
WEAK void (*sheng_user_exit_hook)(int, int, uint32_t, uint64_t, const char *, const char *);
WEAK void (*sheng_user_fault_hook)(int, const int64_t *, unsigned);
