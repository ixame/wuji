// SPDX-License-Identifier: MIT
#ifndef WUJI_APPLE_ID_H
#define WUJI_APPLE_ID_H

/*
 * wuji-f 0x10000000, reclaimed from the unused microphone reservation.
 *
 * With this bit set, hvg_sysctl.c uses a built-in vmm-hide list when the
 * command line has no explicit vmm-hide= argument:
 *   backboardd,adid,fairplayd,fairplaydeviceidentityd,akd
 *
 * F2/F3: with this bit set, BootWatchdogPolicy.c also leaves com.apple.adid
 * and com.apple.fairplayd.A2 enabled instead of disabling them through lite=1.
 * identityservicesd and the other lite jobs remain disabled. No credential
 * is handled by the port and the bit is not part of the default board.toml
 * wuji-f value.
 */
#define WUJI_F_APPLE_ID 0x10000000u

#endif
