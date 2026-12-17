/*
 * Wuji (Lenovo TB324ZC, SM8850, iPadOS 27 24A446) Adreno 840 IOKit user client: NativeAdreno user-client ABI v2
 * (kits/wuji/adreno/NativeAdrenoABI.h, a copy of UniXNU drivers/Adreno740/NativeAdrenoABI.h).
 *
 * Ported from UniXNU-pudding scripts/pudding_adreno_uc.cpp (data-a-live wsl/PandoraAdrenoGpu.cpp, ABI v1) on top of WujiGpu.c's
 * pandora_gpu_* API: the 'NTNL' tunnel, open type 0x4147, the method table, BoCpuMap through clientMemoryForType and BoImport are
 * pudding's. v2 changes: Query reports abi_version 2 with NativeAdrenoParamsHostImport only; SetPriority (17) succeeds as a no-op; Note
 * (18) is checked as NativeAdrenoPublish.cpp checks it and logged a few times; SubmitManifest (19) and GetSurfaceGen (20) are
 * unsupported (their flags are not advertised).
 *
 * The entry points are the ones UniXNU's staged AGXAccelerator (drivers/Adreno740/NativeAdrenoAccelerator.cpp) calls:
 * native_adreno_new_user_client and native_adreno_note_property_read. The connection class is named AGXDeviceUserClient, as
 * NativeAdrenoPublish.cpp names it, for the original sandbox profiles; it derives from the kernel's own IOUserClient only, so its
 * static initializer may run at boot.
 */
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <stdarg.h>
#include <stddef.h>
#include <string.h>
#include <sys/errno.h>
#include <sys/proc.h>
#include "adreno/NativeAdrenoABI.h"

extern "C" {
void pudding_fbcon_mark(const char *);   /* WujiGpuShim.c: the kernel log */
int pandora_gpu_open(void);
void pandora_gpu_close(int client);
void pandora_gpu_window(int client, uint64_t *start, uint64_t *size);
int pandora_gpu_bo_alloc(int client, uint64_t bytes, uint32_t align_log2, uint64_t *handle);
int pandora_gpu_bo_map(int client, uint64_t handle, uint64_t iova, uint32_t perm);
int pandora_gpu_bo_free(int client, uint64_t handle);
int pandora_gpu_bo_lease(int client, uint64_t handle, int delta, uint32_t *token, uint64_t *bytes,
    uint32_t *leases);
int pandora_gpu_token_phys(int client, uint32_t token, uint64_t *pa, uint64_t *bytes);
int pandora_gpu_bo_meta(int client, uint64_t handle, bool set, char *text, uint32_t *len);
int pandora_gpu_submit(int client, const uint64_t *iova, const uint64_t *bytes, unsigned n, uint64_t *fence);
void pandora_gpu_check_handles(int client, const uint64_t *handle, const uint64_t *iova, const uint64_t *bytes,
    unsigned n);
int pandora_gpu_wait(uint64_t fence, uint64_t timeout_ns);
uint64_t pandora_gpu_timestamp(void);
uint32_t pandora_gpu_chip_id(void);
uint32_t pandora_gpu_coherent(void);
void pandora_gpu_set_noncoherent(uint64_t pa, uint64_t bytes);
int pandora_gpu_bo_import(int client, const uint64_t *pages, uint32_t n, void *ref, bool readonly,
    uint64_t *handle);
void pandora_gpu_release_ref(void *ref);
IOReturn native_adreno_new_user_client(IOService *provider, task_t owningTask, void *securityID, UInt32 type,
    OSDictionary *properties, IOUserClient **handler, unsigned limit);
void native_adreno_note_property_read(const char *key);
}

#define PUDDING_GPU_OPEN_TYPE   0x4147u
#define PUDDING_GPU_TUNNEL      0x4e544e4cu     /* 'NTNL' */
/* The official display hand-off (drivers/Adreno740/NativeAdrenoPublish.cpp, drivers/GopFramebuffer/NativeGOPPresenter.cpp). */
#define WUJI_HANDOFF_BASE       0x7000u
#define WUJI_HANDOFF_LAST       0x7003u
#define WUJI_SCANOUT_TYPE       0x5343u
#define WUJI_HANDOFF_OPEN_TYPE  0x4148u
extern "C" IOReturn native_gop_handoff_call(uint32_t op, task_t task, const void *in, size_t inSize, void *out, size_t outSize);
extern "C" IOMemoryDescriptor *native_gop_handoff_memory(void);
extern "C" unsigned int ml_phys_read_word(vm_offset_t paddr);
/* wuji apfs-61: what the GPU's frames leave in the scanout. After completed swaps 1, 30, 300, 3000: words of the scanout
 * (rows 0..399, which the plugin's check compares) and of the newest large import's first page, read by physical address. */
static volatile uint64_t wuji_scanout_pa, wuji_last_import_pa;
static volatile bool wuji_last_import_contig;
static void uc_log(const char *fmt, ...) __printflike(1, 2);
/* The frame the display last offered (NGPSwap: sequence, address in the waiting task, bytes, stride, width, height, format). */
static struct { uint64_t sequence, address, bytes, stride; uint32_t width, height, format, reserved; } wuji_last_swap;
/* A brightness thumbnail (50 x 80, every 32nd pixel) of the offered frame, read by physical address through its pages in the
 * calling task: what the compositor really left in it, whatever the plugin's cached view says. */
static void
wuji_thumb_source(uint32_t n)
{
	const uint64_t va = wuji_last_swap.address, bytes = wuji_last_swap.bytes, stride = wuji_last_swap.stride;
	if (!va || !bytes || !stride) {
		uc_log("[PUGPU-SRC] %u: no frame", n);
		return;
	}
	IOMemoryDescriptor *md = IOMemoryDescriptor::withAddressRange((mach_vm_address_t)va, (mach_vm_size_t)bytes, kIODirectionOut,
	    current_task());
	if (md == nullptr || md->prepare() != kIOReturnSuccess) {
		uc_log("[PUGPU-SRC] %u: frame va %llx not readable", n, (unsigned long long)va);
		OSSafeReleaseNULL(md);
		return;
	}
	uint32_t lit = 0;
	for (uint32_t y = 0; y < 2560 && (uint64_t)y * stride < bytes; y += 32) {
		char line[51];
		for (uint32_t x = 0; x < 50; x++) {
			IOByteCount len = 0;
			const addr64_t pa = md->getPhysicalSegment((IOByteCount)(y * stride + x * 32 * 4), &len, kIOMemoryMapperNone);
			const uint32_t w = pa ? ml_phys_read_word((vm_offset_t)pa) : 0;
			const uint32_t l = (((w >> 16) & 0xff) + ((w >> 8) & 0xff) + (w & 0xff)) / 3;
			lit += l > 16;
			line[x] = "0123456789abcdef"[l >> 4];
		}
		line[50] = 0;
		if (n == 300 || n == 3000) {
			uc_log("[PUGPU-SRC] %u %02u %s", n, y / 32, line);
		}
	}
	uc_log("[PUGPU-SRC] %u: seq %llu va %llx bytes %llx stride %llu %ux%u format %u: %u/4000 samples lit", n,
	    (unsigned long long)wuji_last_swap.sequence, (unsigned long long)va, (unsigned long long)bytes,
	    (unsigned long long)stride, wuji_last_swap.width, wuji_last_swap.height, wuji_last_swap.format, lit);
	md->complete();
	md->release();
}
static void uc_log(const char *fmt, ...) __printflike(1, 2);
/* Bring-up only: reads the scanout back word by word, up to thousands of uncached physical reads in one call. Off since v21. */
#define WUJI_SAMPLE_SCANOUT 0
static void
wuji_sample_scanout(void)
{
	static uint32_t completes;
	const uint32_t n = ++completes;
	const uint64_t pa = wuji_scanout_pa;
	if (!pa || (n != 1 && n != 30 && n != 300 && n != 3000)) {
		return;
	}
	uint32_t nonzero = 0, first = 0, mid = 0, srcw[4] = {};
	for (uint32_t x = 0; x < 1600; x++) {
		const uint32_t w = ml_phys_read_word((vm_offset_t)(pa + 200 * 6400 + x * 4));
		nonzero += w != 0;
		if (x == 0) {
			first = w;
		} else if (x == 800) {
			mid = w;
		}
	}
	const uint64_t src = wuji_last_import_pa;
	for (uint32_t i = 0; src && i < 4; i++) {
		srcw[i] = ml_phys_read_word((vm_offset_t)(src + 0x800 + i * 4));
	}
	wuji_thumb_source(n);
	/* A 50 x 80 thumbnail of the whole scanout (every 32nd pixel), one hex digit of brightness each, after swaps 300 and 3000. */
	if (n == 300 || n == 3000) {
		for (uint32_t y = 0; y < 2560; y += 32) {
			char line[51];
			for (uint32_t x = 0; x < 50; x++) {
				const uint32_t w = ml_phys_read_word((vm_offset_t)(pa + (uint64_t)y * 6400 + x * 32 * 4));
				const uint32_t l = (((w >> 16) & 0xff) + ((w >> 8) & 0xff) + (w & 0xff)) / 3;
				line[x] = "0123456789abcdef"[l >> 4];
			}
			line[50] = 0;
			uc_log("[PUGPU-THUMB] %u %02u %s", n, y / 32, line);
		}
	}
	uc_log("[PUGPU-UC] scanout after swap %u: row 200 nonzero %u/1600 x0 %08x x800 %08x; last import pa %llx%s +0x800 %08x %08x %08x %08x",
	    n, nonzero, first, mid, (unsigned long long)src, wuji_last_import_contig ? " (contiguous)" : "", srcw[0], srcw[1], srcw[2], srcw[3]);
}
/* wuji-rot-test=<uptime s> (WujiSensors.c): every 100 ms a coarse picture of the panel memory (10 x 16 points), a line when it moved, and a
 * 25 x 20 thumbnail 1 s and 3 s after each simulated turn. */
extern "C" unsigned native_legacy_swap_timeline(char *out, unsigned cap);
extern "C" {extern volatile uint32_t native_legacy_swap_accepted_count, native_legacy_swap_rejected_count, native_legacy_transfer_calls,
    native_legacy_gpu_fallbacks, native_legacy_gpu_last_status;}
static int32_t wuji_rot_start;
/* After each completed swap of the test window: the same 160 points of the offered surface and of the panel memory. */
static void
wuji_rot_compare(void)
{
	static uint32_t lines, lastsum;
	uint64_t ns;
	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	const int32_t ms = (int32_t)(ns / 1000000ull) - wuji_rot_start * 1000;
	const uint64_t pa = wuji_scanout_pa, va = wuji_last_swap.address, bytes = wuji_last_swap.bytes, stride = wuji_last_swap.stride;
	if (!wuji_rot_start || ms < 0 || ms > 9000 || !pa || !va || !bytes || lines > 260) {
		return;
	}
	IOMemoryDescriptor *md = IOMemoryDescriptor::withAddressRange((mach_vm_address_t)va, (mach_vm_size_t)bytes, kIODirectionOut,
	    current_task());
	if (md == nullptr || md->prepare() != kIOReturnSuccess) {
		OSSafeReleaseNULL(md);
		return;
	}
	const uint32_t bpp = wuji_last_swap.format == 1 ? 4 : 8;
	uint32_t sum = 0, differ = 0, first = 0;
	for (uint32_t i = 0; i < 160; i++) {
		const uint32_t y = 80 + (i / 10) * 160, x = 80 + (i % 10) * 160;
		IOByteCount len = 0;
		const addr64_t at = md->getPhysicalSegment((IOByteCount)(y * stride + x * bpp), &len, kIOMemoryMapperNone);
		const uint32_t w = at ? ml_phys_read_word((vm_offset_t)at) : 0;
		const uint32_t f = ml_phys_read_word((vm_offset_t)(pa + (uint64_t)y * 6400 + x * 4));
		sum = sum * 31 + w;
		differ += (w & 0xffffff) != (f & 0xffffff);
		first = i == 44 ? w : first;
	}
	const addr64_t base = md->getPhysicalSegment(0, NULL, kIOMemoryMapperNone);
	md->complete();
	md->release();
	if (sum != lastsum) {
		lines++;
		uc_log("[SRC] %d ms seq %llu va %llx pa %llx id %u fmt %u %ux%u stride %llu sum %08x mid %08x differ %u", ms,
		    (unsigned long long)wuji_last_swap.sequence, (unsigned long long)va, (unsigned long long)base, wuji_last_swap.reserved,
		    wuji_last_swap.format, wuji_last_swap.width, wuji_last_swap.height, (unsigned long long)stride, sum, first, differ);
	}
	lastsum = sum;
}
static void
wuji_rot_watch(void *, wait_result_t)
{
	uint32_t counted = 0;
	int32_t start = 0;
	static const char arg[] __attribute__((section("__DATA_CONST,__const"))) = "wuji-rot-test";
	PE_parse_boot_argn(arg, &start, sizeof(start));
	wuji_rot_start = start;
	uint8_t last[160] = {};
	uint32_t shown = 0;
	while (start > 0) {
		uint64_t ns;
		absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
		const int32_t ms = (int32_t)(ns / 1000000ull) - start * 1000;
		const uint64_t pa = wuji_scanout_pa;
		if (ms > 26000) {
			break;
		}
		if (ms < -1000 || !pa) {
			IOSleep(100);
			continue;
		}
		uint32_t moved = 0;
		for (uint32_t i = 0; i < 160; i++) {
			const uint32_t w = ml_phys_read_word((vm_offset_t)(pa + (uint64_t)(80 + (i / 10) * 160) * 6400 + (80 + (i % 10) * 160) * 4));
			const uint8_t l = (uint8_t)((((w >> 16) & 0xff) + ((w >> 8) & 0xff) + (w & 0xff)) / 3);
			moved += (l > last[i] ? l - last[i] : last[i] - l) > 8;
			last[i] = l;
		}
		if (moved) {
			uc_log("[ROT] %d ms: %u of 160 points moved", ms, moved);
		}
		if (native_legacy_swap_accepted_count != counted) {
			counted = native_legacy_swap_accepted_count;
			uc_log("[ROT] %d ms: swaps %u refused %u copied %u fallbacks %u status %x", ms, counted, native_legacy_swap_rejected_count,
			    native_legacy_transfer_calls, native_legacy_gpu_fallbacks, native_legacy_gpu_last_status);
		}
		const uint32_t due = ms < 0 ? 0 : (uint32_t)(ms / 4000) * 2 + (ms % 4000 >= 3000 ? 2 : ms % 4000 >= 1000 ? 1 : 0);
		if (due > shown) {
			shown = due;
		}
		IOSleep(100);
	}
	thread_terminate(current_thread());
}
#define PUDDING_GPU_PROBE       0xffffffffu
#define PUDDING_GPU_SUBMIT16_BYTES (offsetof(NativeAdrenoAbiSubmit, buffers) + 16 * sizeof(NativeAdrenoAbiSubmitBuffer))
#define PUDDING_GPU_TOKENS      4096u
#define PUDDING_GPU_MAX_BO_SHIFT 28u            /* v1's NativeAdrenoAbiMaxBoBytesShift (256 MiB), gone from v2 */
#define PUDDING_GPU_METHODS     (NativeAdrenoMethodGetSurfaceGen + 1)

static void
uc_log(const char *fmt, ...)
{
	char buf[256];
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (n > 0) {
		pudding_fbcon_mark(buf);
	}
}

/* wuji: uc_log with the format in __DATA_CONST (as WujiLog.h's WUJI_LOG): the kernel's __TEXT hole is full. */
#define UC_LOG(format, ...) do { \
	static const char uc_log_format[] __attribute__((section("__DATA_CONST,__const"))) = format; \
	uc_log(uc_log_format, ##__VA_ARGS__); \
} while (0)

/*
 * wuji B1 (P3): WaitFence per client, split by the caller's timeout: [0] 0 (Turnip's retire sweep asks "done yet?", darwin_collect_retired
 * -> dw_wait_fence_raw(fence, 0)), [1] up to 2 ms, [2] longer; calls and how many returned kIOReturnTimeout. The old counter mixed [0] and
 * [1] for all clients and printed every 1000th (about one line a second while animating). Now a line per client at most every 30 s, with
 * the counts since its last line. Outside the class: its kalloc_type signature is __TEXT.
 */
#define UC_FENCE_CLIENTS 16u
static uint32_t uc_fence_calls[UC_FENCE_CLIENTS][3], uc_fence_timeouts[UC_FENCE_CLIENTS][3];
static uint64_t uc_fence_since[UC_FENCE_CLIENTS], uc_fence_span;

static void
uc_fence_count(int client, uint64_t timeout_ns, bool timed_out)
{
	if (client < 0 || (unsigned)client >= UC_FENCE_CLIENTS) {
		return;
	}
	const unsigned c = (unsigned)client, k = timeout_ns == 0 ? 0u : timeout_ns <= 2000000ull ? 1u : 2u;
	__atomic_add_fetch(&uc_fence_calls[c][k], 1u, __ATOMIC_RELAXED);
	if (timed_out) {
		__atomic_add_fetch(&uc_fence_timeouts[c][k], 1u, __ATOMIC_RELAXED);
	}
	if (!__atomic_load_n(&uc_fence_span, __ATOMIC_RELAXED)) {
		uint64_t span = 0;
		nanoseconds_to_absolutetime(30ull * NSEC_PER_SEC, &span);
		__atomic_store_n(&uc_fence_span, span, __ATOMIC_RELAXED);
	}
	const uint64_t now = mach_absolute_time();
	uint64_t since = __atomic_load_n(&uc_fence_since[c], __ATOMIC_RELAXED);
	if (!since) {
		(void)__atomic_compare_exchange_n(&uc_fence_since[c], &since, now, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
		return;
	}
	if (now - since < uc_fence_span ||
	    !__atomic_compare_exchange_n(&uc_fence_since[c], &since, now, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
		return;
	}
	uint32_t n[3], t[3];
	for (unsigned i = 0; i < 3; i++) {
		n[i] = __atomic_exchange_n(&uc_fence_calls[c][i], 0u, __ATOMIC_RELAXED);
		t[i] = __atomic_exchange_n(&uc_fence_timeouts[c][i], 0u, __ATOMIC_RELAXED);
	}
	uint64_t ns = 0;
	absolutetime_to_nanoseconds(now - since, &ns);
	char who[20];
	proc_selfname(who, sizeof(who));
	UC_LOG("[PUGPU-UC] client %d (%s) fence waits in %llu s: timeout 0: %u (%u not done), up to 2 ms: %u (%u timed out), longer: %u "
	    "(%u timed out)", client, who, ns / NSEC_PER_SEC, n[0], t[0], n[1], t[1], n[2], t[2]);
}

static IOReturn
pudding_gpu_ret(int err)
{
	switch (err) {
	case 0: return kIOReturnSuccess;
	case EINVAL: return kIOReturnBadArgument;
	case ENOMEM: return kIOReturnNoMemory;
	case EBUSY: return kIOReturnBusy;
	case ETIMEDOUT: return kIOReturnTimeout;
	case ENXIO: return kIOReturnNotReady;
	default: return kIOReturnError;
	}
}

class AGXDeviceUserClient : public IOUserClient {
	OSDeclareDefaultStructors(AGXDeviceUserClient);

public:
	int client_ = -1;
	bool handoff_ = false;                      /* open type 0x4148: the display hand-off only, no GPU window */
	task_t task_ = TASK_NULL;                   /* opening task: BoImport pins its pages */
	IOMemoryDescriptor **views_ = nullptr;      /* per CPU-view token, kept until its last lease */

	void free(void) APPLE_KEXT_OVERRIDE;
	IOReturn clientClose(void) APPLE_KEXT_OVERRIDE;
	IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options,
	    IOMemoryDescriptor **memory) APPLE_KEXT_OVERRIDE;
	IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args,
	    IOExternalMethodDispatch *dispatch, OSObject *target, void *reference) APPLE_KEXT_OVERRIDE;
	IOReturn method(uint32_t m, const uint8_t *in, uint32_t in_len, uint8_t *out, uint32_t out_len);
};

OSDefineMetaClassAndStructors(AGXDeviceUserClient, IOUserClient);

void
AGXDeviceUserClient::free(void)
{
	if (views_ != nullptr) {
		for (unsigned i = 0; i < PUDDING_GPU_TOKENS; i++) {
			if (views_[i] != nullptr) {
				views_[i]->release();
			}
		}
		IOFree(views_, PUDDING_GPU_TOKENS * sizeof(views_[0]));
		views_ = nullptr;
	}
	IOUserClient::free();
}

IOReturn
AGXDeviceUserClient::clientClose(void)
{
	if (client_ >= 0) {
		pandora_gpu_close(client_);
		client_ = -1;
	}
	terminate();
	return kIOReturnSuccess;
}

/* TYPE is a token from BoCpuMap: the buffer's physical range (pool pages, wired for good). */
IOReturn
AGXDeviceUserClient::clientMemoryForType(UInt32 type, IOOptionBits *options,
    IOMemoryDescriptor **memory)
{
	/* As the official NativeAdrenoPublish.cpp: memory type NativeAdrenoScanoutType is the writable firmware scanout of the
	 * display hand-off (drivers/GopFramebuffer, fb-gpu=1), device memory never cached by the CPU. */
	if (type == WUJI_SCANOUT_TYPE) {
		IOMemoryDescriptor *scanout = native_gop_handoff_memory();   /* already retained for the caller */
		if (scanout == nullptr || options == nullptr) {
			return kIOReturnNotReady;
		}
		*memory = scanout;
		*options = kIOMapAnywhere | kIOMapInhibitCache;
		{
			IOByteCount seg = 0;
			const addr64_t pa = scanout->getPhysicalSegment(0, &seg, kIOMemoryMapperNone);
			if (!wuji_scanout_pa) {
				thread_t watch = NULL;
				if (kernel_thread_start(wuji_rot_watch, NULL, &watch) == KERN_SUCCESS) {
					thread_deallocate(watch);
				}
			}
			wuji_scanout_pa = pa;
		pandora_gpu_set_noncoherent(pa, scanout->getLength());
		uc_log("[PUGPU-UC] scanout for the hand-off: pa %llx segment %llx length %llx", (unsigned long long)pa,
			    (unsigned long long)seg, (unsigned long long)scanout->getLength());
		}
		return kIOReturnSuccess;
	}
	uint64_t pa = 0, bytes = 0;
	if (client_ < 0 || type < 1 || type > PUDDING_GPU_TOKENS ||
	    pandora_gpu_token_phys(client_, type, &pa, &bytes)) {
		return kIOReturnBadArgument;
	}
	IOMemoryDescriptor *md = views_[type - 1];
	if (md == nullptr) {
		md = IOMemoryDescriptor::withPhysicalAddress((IOPhysicalAddress)pa, (IOByteCount)bytes,
		    kIODirectionInOut);
		if (md == nullptr) {
			return kIOReturnNoMemory;
		}
		views_[type - 1] = md;
	}
	md->retain();
	*memory = md;
	/* wuji: pool buffers are non-cacheable for the GPU (no hardware coherence here, WujiGpu gpu_hw_coherent), so every CPU
	 * view is write-combined whatever the caller asked: OwnedCoherent then holds without cache maintenance. */
	if (options != nullptr) {
		*options = (*options & ~kIOMapCacheMask) | kIOMapWriteCombineCache;
	}
	return kIOReturnSuccess;
}

/* Exact input and output sizes per method (NativeAdrenoABI.h v2); 0xffff = not supported. */
static const uint16_t pudding_gpu_sizes[PUDDING_GPU_METHODS][2] = {
	{ 0xffff, 0xffff },
	{ 0, sizeof(NativeAdrenoAbiParams) },
	{ sizeof(NativeAdrenoAbiBoAlloc), sizeof(NativeAdrenoAbiBoAllocReply) },
	{ sizeof(NativeAdrenoAbiBoMap), sizeof(NativeAdrenoAbiBoMapReply) },
	{ sizeof(NativeAdrenoAbiBoFree), 0 },
	{ sizeof(NativeAdrenoAbiSubmit), sizeof(NativeAdrenoAbiSubmitReply) },
	{ sizeof(NativeAdrenoAbiWaitFence), 0 },
	{ 0, sizeof(NativeAdrenoAbiTimestamp) },
	{ 0, sizeof(NativeAdrenoAbiStatus) },
	{ sizeof(NativeAdrenoAbiMetadata), 0 },
	{ sizeof(NativeAdrenoAbiMetadata), sizeof(NativeAdrenoAbiMetadata) },
	{ 0xffff, 0xffff },                                     /* CreateQueue: queue 0 only */
	{ 0xffff, 0xffff },                                     /* CloseQueue */
	{ sizeof(NativeAdrenoAbiBoCpuMap), sizeof(NativeAdrenoAbiBoCpuMapReply) },
	{ sizeof(NativeAdrenoAbiBoCpuUnmap), 0 },
	{ 0, sizeof(NativeAdrenoAbiDeviceInfo) },
	{ sizeof(NativeAdrenoAbiBoImport), sizeof(NativeAdrenoAbiBoAllocReply) },
	{ sizeof(NativeAdrenoAbiPriority), 0 },                 /* v2 SetPriority */
	{ sizeof(NativeAdrenoAbiNote), 0 },                     /* v2 Note */
	{ 0xffff, 0xffff },                                     /* v2 SubmitManifest: NativeAdrenoParamsSubmitManifest not set */
	{ 0xffff, 0xffff },                                     /* v2 GetSurfaceGen: NativeAdrenoParamsSubmitManifestSeed not set */
};

IOReturn
AGXDeviceUserClient::method(uint32_t m, const uint8_t *in, uint32_t in_len, uint8_t *out, uint32_t out_len)
{
	if (m >= PUDDING_GPU_METHODS || pudding_gpu_sizes[m][0] == 0xffff) {
		return kIOReturnUnsupported;
	}
	/* Submit also accepts the upstream 16-buffer layout (416 bytes). */
	const bool legacySubmit = m == NativeAdrenoMethodSubmit && in_len == PUDDING_GPU_SUBMIT16_BYTES;
	if ((in_len != pudding_gpu_sizes[m][0] && !legacySubmit) || out_len != pudding_gpu_sizes[m][1]) {
		return kIOReturnBadArgument;
	}
	switch (m) {
	case NativeAdrenoMethodQuery: {
		/* OwnedCoherent with WujiGpu's IO-coherent user mappings (pandora_gpu_coherent, boot-arg wuji-gpu-coherent): Turnip then
		 * offers the HOST_CACHED|HOST_COHERENT memory type the official runtime's floor requires (wuji apfs-56: "no bundled Vulkan
		 * device meets the runtime contract ... HOST_CACHED_BIT") and maps the CPU view copy-back, as the official driver's
		 * ownedCoherent(). */
		NativeAdrenoAbiParams p = { NativeAdrenoAbiVersion, 32, 36,
			NativeAdrenoParamsHostImport | (pandora_gpu_coherent() ? NativeAdrenoParamsOwnedCoherent : 0u),
			1ull << PUDDING_GPU_MAX_BO_SHIFT };
		memcpy(out, &p, sizeof(p));
		return kIOReturnSuccess;
	}
	case NativeAdrenoMethodBoAlloc: {
		NativeAdrenoAbiBoAlloc a;
		NativeAdrenoAbiBoAllocReply r;
		memcpy(&a, in, sizeof(a));
		if (a.contiguous > 1) {
			return kIOReturnBadArgument;
		}
		int err = pandora_gpu_bo_alloc(client_, a.bytes, a.align_log2, &r.handle);
		memcpy(out, &r, sizeof(r));
		return pudding_gpu_ret(err);
	}
	case NativeAdrenoMethodBoMap: {
		NativeAdrenoAbiBoMap a;
		memcpy(&a, in, sizeof(a));
		/* Mapped normal non-cacheable, outer shareable, as Turnip asks (writeback 0, share 2). */
		if (a.reserved || a.writeback || a.shareability != 2) {
			return kIOReturnUnsupported;
		}
		NativeAdrenoAbiBoMapReply r = { a.iova };
		memcpy(out, &r, sizeof(r));
		const int err = pandora_gpu_bo_map(client_, a.handle, a.iova, a.permissions);
		if (err) {
			uint64_t ws = 0, wsz = 0;
			pandora_gpu_window(client_, &ws, &wsz);
			uc_log("[PUGPU-UC] client %d BoMap handle %llx iova %llx perm %x refused (%d); window %llx+%llx", client_,
			    (unsigned long long)a.handle, (unsigned long long)a.iova, a.permissions, err, (unsigned long long)ws,
			    (unsigned long long)wsz);
		}
		return pudding_gpu_ret(err);
	}
	case NativeAdrenoMethodBoFree: {
		NativeAdrenoAbiBoFree a;
		memcpy(&a, in, sizeof(a));
		return pudding_gpu_ret(pandora_gpu_bo_free(client_, a.handle));
	}
	case NativeAdrenoMethodSubmit: {
		NativeAdrenoAbiSubmit a;
		const size_t head = offsetof(NativeAdrenoAbiSubmit, buffers);
		memcpy(&a, in, head);
		const uint32_t max = (uint32_t)((in_len - head) / sizeof(NativeAdrenoAbiSubmitBuffer));
		if (!a.buffer_count || a.buffer_count > max || a.reserved || a.queue) {
			return kIOReturnBadArgument;
		}
		if (a.wait_fence && pandora_gpu_wait(a.wait_fence, a.wait_timeout_ns)) {
			return kIOReturnTimeout;
		}
		const vm_size_t list = a.buffer_count * sizeof(uint64_t);
		uint64_t *iova = (uint64_t *)IOMallocData(list);
		uint64_t *bytes = (uint64_t *)IOMallocData(list);
		uint64_t *handle = (uint64_t *)IOMallocData(list);
		int err = ENOMEM;
		NativeAdrenoAbiSubmitReply r = { 0 };
		if (iova != nullptr && bytes != nullptr && handle != nullptr) {
			for (unsigned i = 0; i < a.buffer_count; i++) {
				NativeAdrenoAbiSubmitBuffer b;
				memcpy(&b, in + head + i * sizeof(b), sizeof(b));
				iova[i] = b.iova;
				bytes[i] = b.bytes;
				handle[i] = b.handle;
			}
			pandora_gpu_check_handles(client_, handle, iova, bytes, a.buffer_count);
			err = pandora_gpu_submit(client_, iova, bytes, a.buffer_count, &r.fence);
		}
		if (iova != nullptr) {
			IOFreeData(iova, list);
		}
		if (bytes != nullptr) {
			IOFreeData(bytes, list);
		}
		if (handle != nullptr) {
			IOFreeData(handle, list);
		}
		memcpy(out, &r, sizeof(r));
		return pudding_gpu_ret(err);
	}
	case NativeAdrenoMethodWaitFence: {
		NativeAdrenoAbiWaitFence a;
		memcpy(&a, in, sizeof(a));
		return pudding_gpu_ret(pandora_gpu_wait(a.fence, a.timeout_ns));
	}
	case NativeAdrenoMethodGetStatus: {
		NativeAdrenoAbiStatus r = { 0, 0 };
		memcpy(out, &r, sizeof(r));
		return kIOReturnSuccess;
	}
	case NativeAdrenoMethodGetTimestamp: {
		NativeAdrenoAbiTimestamp r = { pandora_gpu_timestamp() };
		memcpy(out, &r, sizeof(r));
		return kIOReturnSuccess;
	}
	case NativeAdrenoMethodSetMetadata:
	case NativeAdrenoMethodGetMetadata: {
		NativeAdrenoAbiMetadata a;
		memcpy(&a, in, sizeof(a));
		bool set = m == NativeAdrenoMethodSetMetadata;
		if (a.reserved || (set && a.bytes > NativeAdrenoAbiMetadataBytes)) {
			return kIOReturnBadArgument;
		}
		uint32_t len = set ? a.bytes : 0;
		int err = pandora_gpu_bo_meta(client_, a.handle, set, a.text, &len);
		if (set && err == EINVAL && a.bytes > 0) {
			static uint32_t meta_logs = 0;
			if (++meta_logs <= 128u) {
				char pname[32];
				proc_selfname(pname, sizeof(pname));
				uc_log("[PUGPU-META] %s: %.*s", pname, (int)a.bytes, a.text);
			}
		}
		if (!set && !err) {
			if (len > a.bytes) {
				return kIOReturnNoSpace;
			}
			a.bytes = len;
			memcpy(out, &a, sizeof(a));
		}
		return pudding_gpu_ret(err);
	}
	case NativeAdrenoMethodBoCpuMap: {
		NativeAdrenoAbiBoCpuMap a;
		NativeAdrenoAbiBoCpuMapReply r = { 0, 0, 0 };
		uint32_t leases;
		memcpy(&a, in, sizeof(a));
		int err = pandora_gpu_bo_lease(client_, a.handle, 1, &r.token, &r.bytes, &leases);
		memcpy(out, &r, sizeof(r));
		return pudding_gpu_ret(err);
	}
	case NativeAdrenoMethodBoCpuUnmap: {
		NativeAdrenoAbiBoCpuUnmap a;
		uint32_t token, leases;
		uint64_t bytes;
		memcpy(&a, in, sizeof(a));
		if (a.reserved || pandora_gpu_bo_lease(client_, a.handle, 0, &token, &bytes, &leases) ||
		    token != a.token || !leases) {
			return kIOReturnBadArgument;
		}
		int err = pandora_gpu_bo_lease(client_, a.handle, -1, &token, &bytes, &leases);
		if (!err && !leases && views_[token - 1] != nullptr) {
			views_[token - 1]->release();
			views_[token - 1] = nullptr;
		}
		return pudding_gpu_ret(err);
	}
	case NativeAdrenoMethodBoImport: {
		NativeAdrenoAbiBoImport a;
		NativeAdrenoAbiBoAllocReply r = { 0 };
		memcpy(&a, in, sizeof(a));
		if (!a.bytes || ((a.address | a.bytes) & 0xfff) || a.bytes > (1ull << PUDDING_GPU_MAX_BO_SHIFT)) {
			return kIOReturnBadArgument;
		}
		IOMemoryDescriptor *md = IOMemoryDescriptor::withAddressRange((mach_vm_address_t)a.address,
		    (mach_vm_size_t)a.bytes, kIODirectionInOut, task_);
		if (md == nullptr) {
			return kIOReturnNoMemory;
		}
		IOReturn ret = md->prepare();
		bool readonly = false;
		if (ret == KERN_PROTECTION_FAILURE) {
			md->release();
			md = IOMemoryDescriptor::withAddressRange((mach_vm_address_t)a.address,
			    (mach_vm_size_t)a.bytes, kIODirectionOut, task_);
			if (md == nullptr) {
				return kIOReturnNoMemory;
			}
			ret = md->prepare();
			readonly = true;
		}
		if (ret != kIOReturnSuccess) {
			md->release();
			return ret;
		}
		const uint32_t n = (uint32_t)(a.bytes >> 12);
		uint64_t *pages = (uint64_t *)IOMallocData(n * sizeof(uint64_t));
		bool whole = pages != nullptr;
		for (uint32_t i = 0; whole && i < n; i++) {
			IOByteCount len = 0;
			pages[i] = md->getPhysicalSegment((IOByteCount)i << 12, &len, kIOMemoryMapperNone);
			whole = pages[i] && !(pages[i] & 0xfff) && len >= 0x1000;
		}
		int err = whole ? pandora_gpu_bo_import(client_, pages, n, md, readonly, &r.handle) : EINVAL;
		/* wuji apfs-59: the display's surfaces and scanout (16 MiB and up): where their pages really are. */
		if (pages != nullptr && a.bytes >= (8ull << 20)) {
			static uint32_t big_logs;
			uint32_t runs = 1;
			for (uint32_t i = 1; whole && i < n; i++) {
				runs += pages[i] != pages[i - 1] + 0x1000;
			}
			if (task_ != TASK_NULL) {
				wuji_last_import_pa = pages[0];
				wuji_last_import_contig = runs == 1;
			}
			if (++big_logs <= 24u) {
				char who[20];
				proc_selfname(who, sizeof(who));
				uc_log("[PUGPU-UC] import %s: va %llx bytes %llx pa %llx..%llx runs %u ro %d whole %d err %d", who,
				    (unsigned long long)a.address, (unsigned long long)a.bytes, (unsigned long long)pages[0],
				    whole ? (unsigned long long)pages[n - 1] : 0ull, runs, readonly, whole, err);
			}
		}
		if (pages != nullptr) {
			IOFreeData(pages, n * sizeof(uint64_t));
		}
		if (err) {
			md->complete();
			md->release();
		}
		memcpy(out, &r, sizeof(r));
		return pudding_gpu_ret(err);
	}
	case NativeAdrenoMethodGetDeviceInfo: {
		/* Adreno 840v2 (0x44050a31), 18 MiB GMEM at 64 MiB, UBWC 6.0 HBB 16 swizzle 2+3 8ch. */
		NativeAdrenoAbiDeviceInfo d = {};
		d.chip_id = pandora_gpu_chip_id();
		d.gmem_bytes = 18u << 20;
		d.gmem_base = 64ull << 20;
		d.uche_trap_base = 0x1fffffffff000ull;
		pandora_gpu_window(client_, &d.va_start, &d.va_size);
		d.highest_bank_bit = 16;
		d.ubwc_swizzle = 6;
		d.macrotile_mode = 1;
		d.ubwc_version = 6;
		d.flags = NativeAdrenoDeviceClientIova;
		memcpy(out, &d, sizeof(d));
		return kIOReturnSuccess;
	}
	case NativeAdrenoMethodSetPriority: {
		/* One ring here: the priority is accepted and not used. Range check from NativeAdrenoPublish.cpp. */
		NativeAdrenoAbiPriority a;
		memcpy(&a, in, sizeof(a));
		return a.foreground > 5 || a.background > 5 ? kIOReturnBadArgument : kIOReturnSuccess;
	}
	case NativeAdrenoMethodNote: {
		/* Checks from NativeAdrenoPublish.cpp; the first few notes go to the log, the rest are dropped. */
		NativeAdrenoAbiNote a;
		memcpy(&a, in, sizeof(a));
		if ((a.kind != NativeAdrenoNotePass && a.kind != NativeAdrenoNotePipeline) || a.count > NativeAdrenoNoteWords) {
			return kIOReturnBadArgument;
		}
		static uint32_t note_logs = 0;
		if (__atomic_add_fetch(&note_logs, 1, __ATOMIC_RELAXED) <= 4u) {
			char pname[32];
			proc_selfname(pname, sizeof(pname));
			uc_log("[PUGPU-NOTE] %s kind %u words %u: %08x %08x %08x %08x", pname, a.kind, a.count,
			    a.count > 0 ? a.words[0] : 0, a.count > 1 ? a.words[1] : 0, a.count > 2 ? a.words[2] : 0,
			    a.count > 3 ? a.words[3] : 0);
		}
		return kIOReturnSuccess;
	}
	}
	return kIOReturnUnsupported;
}

IOReturn
AGXDeviceUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *args,
    __unused IOExternalMethodDispatch *dispatch, __unused OSObject *target, __unused void *reference)
{
	if ((client_ < 0 && !handoff_) || args->scalarInputCount || args->scalarOutputCount ||
	    args->structureInputDescriptor != nullptr || args->structureOutputDescriptor != nullptr) {
		return kIOReturnBadArgument;
	}
	const uint8_t *in = (const uint8_t *)args->structureInput;
	uint32_t in_len = args->structureInputSize, m = selector, magic = 0;
	if (in_len >= 8) {
		memcpy(&magic, in, 4);
	}
	if (magic == PUDDING_GPU_TUNNEL) {
		memcpy(&m, in + 4, 4);
		in += 8;
		in_len -= 8;
		if (m == PUDDING_GPU_PROBE) {
			args->structureOutputSize = 0;
			return kIOReturnSuccess;
		}
	}
	/* The display hand-off, as the official runTimed: methods 0x7000 + the presenter's NGP_METHOD numbers go to
	 * native_gop_handoff_call unchanged, without the GPU lock (a wait sleeps). */
	if (m >= WUJI_HANDOFF_BASE && m <= WUJI_HANDOFF_LAST) {
		const IOReturn hr = native_gop_handoff_call(m - WUJI_HANDOFF_BASE, current_task(), in, in_len, args->structureOutput,
		    args->structureOutputSize);
		if (m == WUJI_HANDOFF_BASE + 2u && hr == kIOReturnSuccess && args->structureOutputSize >= 48u) {
			memcpy(&wuji_last_swap, args->structureOutput, 48);
		}
		if (m == WUJI_HANDOFF_BASE + 3u) {
			wuji_rot_compare();
			if (WUJI_SAMPLE_SCANOUT) {
				wuji_sample_scanout();
			}
		}
		return hr;
	}
	if (handoff_) {
		return kIOReturnUnsupported;
	}
	/* The official GPU trace method (NativeGpuTrace.h, 0x7102, a 120-byte record): problem records (event 65) carry a line of text
	 * from value[1] on, e.g. the plugin's swaptest=1 known-image results; they go to the log. Other events are accepted and dropped. */
	if (m == 0x7102u) {
		if (in_len != 120u) {
			return kIOReturnBadArgument;
		}
		uint32_t event = 0;
		memcpy(&event, in + 16, 4);
		if (event == 65u) {
			char text[89] = {};
			memcpy(text, in + 32, 88);
			char who[20];
			proc_selfname(who, sizeof(who));
			uc_log("[PUGPU-TRACE] %s: %s", who, text);
		}
		args->structureOutputSize = 0;
		return kIOReturnSuccess;
	}
	uint8_t out[sizeof(NativeAdrenoAbiMetadata)];
	uint32_t out_len = args->structureOutputSize;
	if (out_len > sizeof(out)) {
		return kIOReturnBadArgument;
	}
	IOReturn ret = method(m, in, in_len, out, out_len);
	if (ret == kIOReturnSuccess && out_len) {
		memcpy(args->structureOutput, out, out_len);
	}
	NativeAdrenoAbiWaitFence w = { 0, 0 };
	if (m == NativeAdrenoMethodWaitFence) {
		if (in_len >= sizeof(w)) {
			memcpy(&w, in, sizeof(w));
		}
		uc_fence_count(client_, w.timeout_ns, ret == kIOReturnTimeout);
	}
	if (ret == kIOReturnTimeout && m == NativeAdrenoMethodWaitFence) {
		static uint32_t waits;
		if (w.timeout_ns > 2000000ull && (++waits <= 20 || (waits % 100) == 0)) {
			uc_log("[PUGPU-UC] client %d fence %llu timeout %llu ms (%u long waits)",
			    client_, (unsigned long long)w.fence, (unsigned long long)(w.timeout_ns / 1000000ull), waits);
		}
	} else if (ret != kIOReturnSuccess) {
		uc_log("[PUGPU-UC] client %d method %u in %u out %u -> 0x%x", client_, m, in_len, out_len, ret);
	}
	return ret;
}

static char text_line[80];
static char text_owner[20];
static unsigned text_len;
static unsigned text_lines;
static volatile SInt32 text_busy;

static void
text_flush_locked(void)
{
	if (text_len && ++text_lines <= 256u) {
		text_line[text_len] = 0;
		uc_log("[PUGPU-TEXT] %s: %s", text_owner, text_line);
	}
	text_len = 0;
}

static void
text_flush(void)
{
	while (!OSCompareAndSwap(0, 1, &text_busy)) {
	}
	text_flush_locked();
	text_busy = 0;
}

static void
text_mark(const char *owner, uint32_t v)
{
	while (!OSCompareAndSwap(0, 1, &text_busy)) {
	}
	if (v == 0x7fffu || v == 0x7ffeu || v < 0x7000u) {
		text_flush_locked();
		strlcpy(text_owner, owner, sizeof(text_owner));
	} else if (text_len < 63u) {
		char c = (char)(v & 0xffu);
		text_line[text_len++] = (c >= 0x20 && c < 0x7f) ? c : '.';
		if (text_len == 63u) {
			text_flush_locked();
		}
	}
	text_busy = 0;
}

/*
 * pudding_gpu_new_client with the official signature (drivers/Adreno740/NativeAdrenoAccelerator.cpp). LIMIT (gpu-metal-opens) is not
 * applied: pandora_gpu_open refuses once its client windows are taken.
 */
extern "C" IOReturn
native_adreno_new_user_client(IOService *provider, task_t owningTask, void *securityID, UInt32 type,
    OSDictionary *properties, IOUserClient **handler, unsigned limit)
{
	(void)limit;
	if (handler == nullptr) {
		return kIOReturnBadArgument;
	}
	*handler = nullptr;
	/* Progress markers (open types 0x4147xxxx): refused. Only step values are logged; 0x7000 and up is the plugin's one-character text
	 * stream (NativeAdrenoPublish.cpp), which would take a line per character. */
	if ((type & 0xffff0000u) == 0x41470000u) {
		static uint32_t mark_logs = 0;
		const uint32_t v = type & 0xffffu;
		char mname[32];
		proc_selfname(mname, sizeof(mname));
		/* The plugin's text lines (NativeAdrenoUserTest.h streamText/streamText7: 0x7fff or 0x7ffe, then 0x7000 | each character, at
		 * most 63): gathered and logged as one line when the next line or marker comes, or when it is full (wuji apfs-55: the render
		 * server's "PUB no device" reason was dropped with the characters). */
		text_mark(mname, v);
		if (v < 0x7000u && ++mark_logs <= 128u) {
			uc_log("[PUGPU-MARK] %s 0x%04x", mname, v);
		}
		return kIOReturnUnsupported;
	}
	text_flush();
	/* Open type 0x4148 (official NativeAdrenoHandoffOpenType): a connection serving only the display hand-off; it takes no GPU window. */
	if (type == WUJI_HANDOFF_OPEN_TYPE) {
		AGXDeviceUserClient *h = OSTypeAlloc(AGXDeviceUserClient);
		if (h == nullptr || !h->initWithTask(owningTask, securityID, type, properties)) {
			if (h != nullptr) {
				h->release();
			}
			return kIOReturnNoMemory;
		}
		h->handoff_ = true;
		h->task_ = owningTask;
		if (provider == nullptr || !h->attach(provider) || !h->start(provider)) {
			if (provider != nullptr) {
				h->detach(provider);
			}
			h->release();
			return kIOReturnError;
		}
		char hname[32];
		proc_selfname(hname, sizeof(hname));
		uc_log("[PUGPU-UC] display hand-off connection opened by %s", hname);
		*handler = h;
		return kIOReturnSuccess;
	}
	if (type != PUDDING_GPU_OPEN_TYPE) {
		return kIOReturnUnsupported;
	}
	int c = pandora_gpu_open();
	if (c < 0) {
		uc_log("[PUGPU-UC] open refused (GPU not ready or no free window)");
		return kIOReturnNotReady;
	}
	AGXDeviceUserClient *uc = OSTypeAlloc(AGXDeviceUserClient);
	void *views = IOMallocZero(PUDDING_GPU_TOKENS * sizeof(IOMemoryDescriptor *));
	if (uc == nullptr || views == nullptr || !uc->initWithTask(owningTask, securityID, type, properties)) {
		if (views != nullptr) {
			IOFree(views, PUDDING_GPU_TOKENS * sizeof(IOMemoryDescriptor *));
		}
		if (uc != nullptr) {
			uc->release();
		}
		pandora_gpu_close(c);
		return kIOReturnNoMemory;
	}
	uc->client_ = c;
	uc->task_ = owningTask;
	uc->views_ = (IOMemoryDescriptor **)views;
	if (provider == nullptr || !uc->attach(provider) || !uc->start(provider)) {
		if (provider != nullptr) {
			uc->detach(provider);
		}
		uc->clientClose();
		uc->release();
		return kIOReturnError;
	}
	char name[32];
	proc_selfname(name, sizeof(name));
	uc_log("[PUGPU-UC] client %d opened by %s through %s (NativeAdreno ABI v2)", c, name,
	    provider->getMetaClass()->getClassName());
	*handler = uc;
	return kIOReturnSuccess;
}

/* The accelerator's copyProperty hook (NativeAdrenoAccelerator.cpp): the first readers of MetalPluginName, the Metal discovery. */
extern "C" void
native_adreno_note_property_read(const char *key)
{
	static uint32_t reads = 0;
	if (key != nullptr && !strcmp(key, "MetalPluginName") && __atomic_add_fetch(&reads, 1, __ATOMIC_RELAXED) <= 16u) {
		char name[32];
		proc_selfname(name, sizeof(name));
		uc_log("[PUGPU-UC] MetalPluginName read by %s", name);
	}
}

/* WujiGpu.c: unpin an imported buffer's pages (the descriptor BoImport prepared). */
extern "C" void
pandora_gpu_release_ref(void *ref)
{
	IOMemoryDescriptor *md = (IOMemoryDescriptor *)ref;
	if (md != nullptr) {
		md->complete();
		md->release();
	}
}
