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
 * This is only the F1 Apple ID research step. It does not re-enable any of
 * the daemons that lite=1 disables, does not add boot arguments, and is not
 * part of the default board.toml wuji-f value. F2/F3 must gate each daemon
 * separately after the F1 boot check passes.
 */
#define WUJI_F_APPLE_ID 0x10000000u

#endif
