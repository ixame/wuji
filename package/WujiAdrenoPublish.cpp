/*
 * Wuji (SM8850, iPadOS 27 24A446): publishes UniXNU's staged AGXAccelerator (drivers/Adreno740/NativeAdrenoAccelerator.cpp, built by
 * scripts/build-adreno740-accelerator.py as a late object: its static initializer is not in __mod_init_func) for the original Metal
 * discovery (IOServiceMatching("IOAcceleratorES") -> MetalPluginName -> NativeAdrenoMetal.bundle). Its connections are
 * WujiAdrenoUserClient.cpp's (native_adreno_new_user_client).
 *
 * The sequence is UniXNU-sheng's publishMetal (package/GpuPowerProbe.cpp, boot-arg gpu-metal=1): load the original IOGPUFamily kext,
 * check the parent metaclass (136 bytes), run the staged initializer between preModLoad and postModLoad, create and init the
 * accelerator, set the discovery properties, attach and register it. Differences: it runs on its own thread once WujiGpu.c has reached
 * its user interface (level 14, the first fence issued), only with boot-arg wuji-gpu-metal=1; the parent is the platform expert (wuji
 * has no NativeAdrenoGpuPublished); NativeSandboxGrantProcess names processes, as UniXNU-pudding's pudding_adreno_accel.cpp does,
 * because the kernel's grant (patches/xnu-12377/zzw-native-adreno-sandbox-grant.patch) compares names and has no wildcard.
 */
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSSymbol.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>
#include <kern/thread.h>
#include <stdarg.h>

extern "C" {
void pudding_fbcon_mark(const char *);   /* WujiGpuShim.c: the kernel log */
uint32_t pandora_gpu_issued(void);       /* WujiGpu.c: last fence issued, 0 until the GPU is up (level 14) */
void wuji_adreno_publish(void);
/* The staged AGXAccelerator (NativeAdrenoAccelerator.late.o), as UniXNU-sheng's GpuPowerProbe.cpp declares it. */
void native_adreno_accelerator_static_init(void) __asm__("__GLOBAL__sub_I_NativeAdrenoAccelerator.cpp") __attribute__((weak));
IOService *native_adreno_accelerator_allocate(void) __attribute__((weak));
unsigned native_adreno_accelerator_instance_size(void) __attribute__((weak));
kern_return_t OSKextLoadKextWithIdentifier(const char *);
extern kmod_info_t g_kernel_kmod_info;
}

static void
publish_log(const char *fmt, ...) __printflike(1, 2);
static void
publish_log(const char *fmt, ...)
{
	char buf[192];
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (n > 0) {
		pudding_fbcon_mark(buf);
	}
}

/* Stages as UniXNU-sheng's: 1 kext load attempted, 2 parent metaclass found, 3 own class registered, 4 object created and
 * initialised, 5 published. */
static volatile uint32_t wuji_metal_stage;
static volatile int wuji_metal_status, wuji_metal_kext = -99;

/* UniXNU-sheng package/GpuPowerProbe.cpp publishMetal (iOS branch), with the parent and the grant list noted above. */
static void
publish_metal(void)
{
	wuji_metal_stage = 1;
	if (!native_adreno_accelerator_static_init || !native_adreno_accelerator_allocate || !native_adreno_accelerator_instance_size) {
		wuji_metal_status = kIOReturnUnsupported;
		return;
	}
	wuji_metal_kext = OSKextLoadKextWithIdentifier("com.apple.iokit.IOGPUFamily");
	if (wuji_metal_kext) {
		wuji_metal_status = wuji_metal_kext;
		return;
	}
	const OSSymbol *name = OSSymbol::withCString("IOAcceleratorES");
	const OSMetaClass *parent = name ? OSMetaClass::getMetaClassWithName(name) : nullptr;
	OSSafeReleaseNULL(name);
	if (!parent || parent->getClassSize() != 136) {
		wuji_metal_status = kIOReturnNotFound;
		return;
	}
	wuji_metal_stage = 2;
	void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
	if (!handle) {
		wuji_metal_status = kIOReturnNoResources;
		return;
	}
	native_adreno_accelerator_static_init();
	wuji_metal_status = OSMetaClass::postModLoad(handle);
	if (wuji_metal_status) {
		return;
	}
	if (native_adreno_accelerator_instance_size() != 136) {
		wuji_metal_status = kIOReturnInvalid;
		return;
	}
	wuji_metal_stage = 3;
	IOService *accelerator = native_adreno_accelerator_allocate();
	if (!accelerator) {
		wuji_metal_status = kIOReturnNoMemory;
		return;
	}
	if (!accelerator->init()) {
		accelerator->release();
		wuji_metal_status = kIOReturnError;
		return;
	}
	/* The two keys the original _MTLRegisterDevices helper reads, and the OpenGL bundle key, as UniXNU-sheng sets them. */
	accelerator->setProperty("MetalPluginName", "NativeAdrenoMetal");
	/* As UniXNU-sheng's GpuPowerProbe.cpp: "*", every process that opens the GPU (poster extensions, widgets, MapKit
	 * snapshots, apps: each runs the Metal plugin; a name list left the wallpaper posters with no device). */
	accelerator->setProperty("NativeSandboxGrantProcess", "*");
	accelerator->setProperty("MetalPluginClassName", "NativeAdrenoMetalDevice");
	accelerator->setProperty("IOGLBundleName", "AppleMetalOpenGLRenderer");
	wuji_metal_stage = 4;
	IOService *attachParent = IOService::getPlatform();
	if (!attachParent || !accelerator->attach(attachParent)) {
		accelerator->release();
		wuji_metal_status = kIOReturnNotAttached;
		return;
	}
	accelerator->registerService();
	accelerator->release();   /* the registry's reference keeps it */
	wuji_metal_stage = 5;
}

static void
publish_thread(void *arg, wait_result_t result)
{
	(void)arg;
	(void)result;
	/* WujiGpu.c's bring-up runs on its own thread; level 14 issues the first fence (its self-test). wuji-gpu-metal-wait: seconds. */
	unsigned wait_s = 120;
	(void)PE_parse_boot_argn("wuji-gpu-metal-wait", &wait_s, sizeof(wait_s));
	unsigned waited = 0;
	while (!pandora_gpu_issued() && waited < wait_s * 10u) {
		IOSleep(100);
		waited++;
	}
	if (!pandora_gpu_issued()) {
		publish_log("[PUGPU-UC] AGXAccelerator not published: the GPU did not reach its user interface (level 14) in %u s", wait_s);
	} else {
		publish_metal();
		publish_log("[PUGPU-UC] AGXAccelerator (24A446 IOAcceleratorES) stage %u status 0x%x IOGPUFamily 0x%x after %u ms",
		    wuji_metal_stage, (unsigned)wuji_metal_status, (unsigned)wuji_metal_kext, waited * 100u);
	}
	(void)thread_terminate(current_thread());
}

/* From LegacyDisplayProbe.cpp, right after pudding_gpu_init(). */
extern "C" void
wuji_adreno_publish(void)
{
	static bool started = false;
	unsigned metal = 0;
	if (started || !PE_parse_boot_argn("wuji-gpu-metal", &metal, sizeof(metal)) || metal != 1) {
		return;
	}
	started = true;
	/* Level 14 is asked for with pudding_gpu (or pandora_gpu), as WujiGpu.c's gpu_boot_level reads it. */
	int level = 0;
	if (!PE_parse_boot_argn("pudding_gpu", &level, sizeof(level))) {
		(void)PE_parse_boot_argn("pandora_gpu", &level, sizeof(level));
	}
	if (level < 14) {
		publish_log("[PUGPU-UC] AGXAccelerator not published: pudding_gpu=%d stops before the user interface (14)", level);
		return;
	}
	thread_t thread = nullptr;
	if (kernel_thread_start(publish_thread, nullptr, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
}
