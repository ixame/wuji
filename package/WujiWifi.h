/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * wuji Wi-Fi board hardware layer (WujiWifi.c, GPL-2.0-only, pudding-derived) as a small C API for the official board probe
 * (WujiWifiProbe.cpp, the UniXNU-sheng WifiProbe.cpp shape over Ath12kWifi's nw_abi.h). Only declarations: the probe reaches the
 * hardware through these calls and the addresses they return, so WujiWifi.c stays the one mapper and the one fault latch.
 */
#ifndef WUJI_WIFI_H
#define WUJI_WIFI_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define WUJI_F_WIFI          0x2u        /* survey + milestone 1 (power, PCIe0 link, endpoint, BAR0) */
#define WUJI_F_WIFI_SURVEY   0x10000u    /* with 0x2: reads only, stop before the first write */
#define WUJI_F_WIFI_STACK    0x20000u    /* with 0x2: the official stack: own SMMU arena, iMSI, Ath12kWifi nw_wifi_start */
/* b10 (perf P7) off switch: the stack's worker polls every 1 ms while no MSI is trusted, as before, instead of backing off to 10/20 ms
 * while the station is off or idle (WujiWifiProbe.cpp idleBackoff). Was a GPU experiment bit of another worktree; nothing here reads it. */
#define WUJI_F_WIFI_POLL_1MS 0x40000000u

#define WUJI_WIFI_IOVA       0x20000000ull   /* inside the Android cnss window [0x18000000, 0xb0000000) */
#define WUJI_WIFI_DMA_MIB    96u             /* default arena size (sheng NativeUfs.cpp wifi-dma-mib default) */
#define WUJI_WIFI_DMA_MIB_MIN 48u
#define WUJI_WIFI_DMA_MIB_MAX 128u

/* The endpoint as milestone 1 left it: BAR0 mapped Device-nGnRnE (PCI MEM 0x40400000, 2 MiB), its configuration space (iATU region 0,
 * bus 1) and the root port's DBI (dm_core 0x4_0000_0000; the DesignWare iMSI registers are at +0x820..+0x830). */
struct wuji_wifi_ep {
	volatile void *bar;
	size_t bar_len;
	volatile uint32_t *cfg;
	volatile uint32_t *dbi;
	uint16_t device_id, msi_cap, pcie_cap;
	volatile uint32_t *parf;        /* PCIe0 PARF (0x1c00000): INT_ALL 0x224/0x228/0x22c, the global interrupt's events */
};

/* The DMA arena: wired pages, CPU-mapped normal non-cacheable, translated for SID 0x1401 by an own apps SMMU context bank at
 * iova..iova+bytes. The first page is reserved for the MSI address (the probe never hands it out). Lives for the boot. */
struct wuji_wifi_arena {
	uint8_t *va;
	uint64_t iova;
	size_t bytes;
	unsigned bank, slot, ranges;
};

extern volatile int32_t wuji_wifi_stats[8];

uint32_t wuji_wifi_board_flags(void);                  /* the boot argument wuji-f, read once */
/* Early boot (LegacyDisplayProbe.cpp, right after pudding_gpu_init, before launchd): with wuji-f 0x2|0x20000 and not 0x10000, reserve
 * the wired DMA arena (wifi-dma-mib, 2 MiB-aligned contiguous first, as sheng's NativeUfs window) and its SMMU table pages, for
 * wuji_wifi_board_dma to take later. Memory only: no register access, no SMMU slot or bank. */
void wuji_wifi_reserve_early(void);
int wuji_wifi_board_link(void);                        /* survey, then milestone 1 (ECANCELED after a survey-only run) */
int wuji_wifi_board_endpoint(struct wuji_wifi_ep *ep); /* after a successful link */
int wuji_wifi_board_dma(unsigned mib, struct wuji_wifi_arena *arena);   /* own context bank for SID 0x1401, bus mastering still off */
int wuji_wifi_board_master(int on);                    /* endpoint command register bit 2; only after wuji_wifi_board_dma */
int wuji_wifi_board_cfg_read(int off, int size, uint32_t *v);    /* nw_board cfg_read: bit 31 = PCIe capability relative, 1/2/4 bytes */
int wuji_wifi_board_cfg_write(int off, int size, uint32_t v);
int wuji_wifi_board_health(void);                      /* 0, or the error that stopped the board (SMMU fault, link down) */
int wuji_wifi_board_fault(uint32_t out[10]);           /* sheng native_ufs_extra_fault layout; 0 before the arena exists */
void wuji_wifi_board_done(int err);                    /* records the result in wuji_wifi_stats[0..1] and logs a failure; an error
                                                        * before wuji_wifi_board_dma took the early arena gives that arena back */

#ifdef __cplusplus
}
#endif
#endif
