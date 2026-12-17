/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The IPC router link on the audio DSP's GLINK (WujiQrtr.c). Everything runs on WujiAudio.cpp's thread, the one that polls that link. */
#ifndef WUJI_QRTR_H
#define WUJI_QRTR_H
#include "QcomGlink.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Registers "IPCRTR" on the link (before the DSP opens it). Nothing unless wuji-f has the sensors bit 0x40. */
void wuji_qrtr_register(QcomGlink *glink);
/* Sends what is queued; after every qcom_glink_poll. Queued packets may make the link ask for another poll. */
void wuji_qrtr_service(void);
#ifdef __cplusplus
}
#endif
#endif
