/*
 * What UniXNU-pudding's GPU driver (WujiGpu.c) takes from the rest of pudding: its log-ring marker (pudding_fbcon_mark,
 * here the kernel log). The release of an imported buffer's pinning reference (pandora_gpu_release_ref) is the user client's
 * (WujiAdrenoUserClient.cpp).
 */
#include <sys/param.h>
#include <sys/systm.h>

void pudding_fbcon_mark(const char *text);
void
pudding_fbcon_mark(const char *text)
{
	printf("%s\n", text);
}

/* Weak default: WujiAdrenoPublish.cpp (built only with the official accelerator objects) replaces it. A weak import alone
 * does not link in the static kernel link (apfs-53). */
__attribute__((weak)) void
wuji_adreno_publish(void)
{
}
