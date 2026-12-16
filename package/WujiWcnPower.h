/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The WCN7860 "Peach" combo chip's shared supplies and RF clock: one owner for Wi-Fi (WujiWifi.c) and Bluetooth (WujiBt.cpp), the
 * shape of UniXNU-sheng package/WcnPower.h (639d6a0; sheng_wcn_power_get/put/owners in WifiProbe.cpp). Votes go through the apps
 * RSC DRV 2 owner (Sm8850Platform/Sm8850Rpmh.h). WLAN_EN (TLMM 16) stays Wi-Fi's and BT_EN (PMH0104 GPIO 5) stays Bluetooth's: each
 * radio takes its vote first and drives its own enable after it (the order proven on apfs-110..118). */
#ifndef WUJI_WCN_POWER_H
#define WUJI_WCN_POWER_H
#ifdef __cplusplus
extern "C" {
#endif
enum { WUJI_WCN_WLAN = 0, WUJI_WCN_BLUETOOTH = 1 };
/* One ownership vote per radio, idempotent until put: the first owner votes the shared rails and clock, each radio its own extra
 * rail; the last put releases. Return 0 or a positive errno. Thread context only. */
int wuji_wcn_power_get(unsigned radio);
int wuji_wcn_power_put(unsigned radio);
/* Bit per radio holding a vote. */
unsigned wuji_wcn_power_owners(void);
#ifdef __cplusplus
}
#endif
#endif
