/*
 * wuji: the boot logo shown with wuji-console-text=0 (patch 0057, osfmk/console/video_console.c), as iBoot draws it on an iPad.
 * It is the IPSW's own applelogo (Firmware/all_flash/applelogo@2420~ipad-USBc-woven.im4p), turned by UniXNU-data-a-live's
 * tools/bootlogo.py into logo.bin and by build-wuji-legacy-display-27.py into wuji_boot_logo.h in the build directory: it is
 * Apple's and never enters the repository. Without it the panel is only cleared to black.
 *
 * The drawing runs from a thread call, every 250 ms until the video console is up (initialize_screen comes after EARLY_BOOT),
 * never from vcputc: apfs-67 drew there, under the console lock, and the boot ended before the UFS log started.
 */
#include <stdint.h>
#include <stddef.h>
#include <kern/startup.h>
#include <kern/thread_call.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include "wuji_boot_logo.h"

extern int printf(const char *, ...) __printflike(1, 2);
extern const uint8_t *volatile wuji_console_logo;
extern volatile uint32_t wuji_console_logo_width, wuji_console_logo_height;
extern int wuji_console_logo_show(void);

static thread_call_t wuji_boot_logo_call;
static unsigned wuji_boot_logo_tries;

static void
wuji_boot_logo_tick(thread_call_param_t p0 __unused, thread_call_param_t p1 __unused)
{
	const uint64_t t0 = mach_absolute_time();
	const int r = wuji_console_logo_show();
	if (r == 0 && ++wuji_boot_logo_tries < 240) {
		uint64_t deadline = 0;
		clock_interval_to_deadline(250, NSEC_PER_MSEC, &deadline);
		(void)thread_call_enter_delayed(wuji_boot_logo_call, deadline);
		return;
	}
	uint64_t ns = 0;
	absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
	printf("wuji-logo: %s (%ux%u, try %u, %llu ms)\n", r > 0 ? "drawn" : r < 0 ? "framebuffer not 32-bit, not drawn" : "no video console",
	    wuji_console_logo_width, wuji_console_logo_height, wuji_boot_logo_tries, ns / NSEC_PER_MSEC);
}

static void
wuji_boot_logo_attach(void)
{
	int text = 0;   /* the boot logo is the default; wuji-console-text=1 brings the -v text back */
	(void)PE_parse_boot_argn("wuji-console-text", &text, sizeof(text));
	if (text != 0) {
		return;
	}
	if (wuji_boot_logo_w != 0 && wuji_boot_logo_h != 0) {
		wuji_console_logo_width = wuji_boot_logo_w;
		wuji_console_logo_height = wuji_boot_logo_h;
		wuji_console_logo = wuji_boot_logo_grey;
	}
	wuji_boot_logo_call = thread_call_allocate_with_priority(wuji_boot_logo_tick, NULL, THREAD_CALL_PRIORITY_KERNEL);
	if (wuji_boot_logo_call != NULL) {
		(void)thread_call_enter(wuji_boot_logo_call);
	}
}
STARTUP(EARLY_BOOT, STARTUP_RANK_LAST, wuji_boot_logo_attach);
