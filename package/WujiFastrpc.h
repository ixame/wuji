/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* FastRPC to the audio DSP's sensors domain, and the file service that domain needs (WujiFastrpc.c). */
#ifndef WUJI_FASTRPC_H
#define WUJI_FASTRPC_H
#include <stdint.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif

/* ---- the file service: no hardware, also built for the host test ---- */
typedef struct WujiFrFiles WujiFrFiles;
/* blob: scripts/stage-sensors-registry.py's archive; kept, not copied. NULL when it is malformed. */
WujiFrFiles *wuji_fr_files(const uint8_t *blob, size_t length);
/* One call of the DSP (handle, scalars, packed input buffers); writes the packed output buffers. Returns the call's result; *out_length 0
 * unless it is 0. The packing is Qualcomm fastrpc's inc/listener_buf.h. in and out are 8-byte aligned. */
int32_t wuji_fr_dispatch(WujiFrFiles *f, uint32_t handle, uint32_t sc, const uint8_t *in, uint32_t in_length, uint8_t *out,
                         uint32_t out_capacity, uint32_t *out_length);
/* [0] calls, [1] opens, [2] opens of absent files, [3] reads, [4] writes, [5] renames, [6] refused calls, [7] files */
extern volatile int32_t wuji_fr_file_stats[8];

/* ---- the link, on WujiAudio.cpp's thread ---- */
struct QcomGlinkChannel;
/* memory: the window the DSP reads and writes (device mapping, 32-bit accesses), pa below 4 GiB, WUJI_FR_WINDOW bytes. */
#define WUJI_FR_WINDOW 0x40000u
int wuji_fastrpc_start(void *glink, volatile uint8_t *memory, uint64_t pa);
void wuji_fastrpc_service(void);
/* 1 when the feature is on (wuji-f 0x40) and the registry archive is on the Data volume; loads it. */
int wuji_fastrpc_wanted(void);
#ifdef __cplusplus
}
#endif
#endif
