/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* WCN7860 power owner (WujiWcnPower.h): sheng WifiProbe.cpp sheng_wcn_power_get/put (one IOLock, an owner mask, the first get votes,
 * the last put releases) over wuji's rails. The supplies, from wuji's Android devicetree (captures/wuji-gpu/wuji.dts):
 *   qcom,cnss-peach  io12 L3G_E0, ant-share L3K_E1 (0x461), aon L2G_E0, dig S2J_E1, rfa1 S8F_E0, rfa2 S7F_E0, cx S1J_E1
 *   bt_peach         vdd12-io L3G_E0, ant-ldo L6K_E1 (0x464), vdd18-aon L2G_E0, aon/dig/rfa0p75 S2J_E1, wlan-aon S1J_E1,
 *                    rfa1p8 S8F_E0, rfa1p25 S7F_E0; clock rpmhcc RF_CLK1 = cmd-db C1A_E0 (WujiWifi.c and WujiBt.cpp vote it alike)
 * so seven supplies and the clock are shared, and each radio has one antenna LDO of its own (Wi-Fi L3K_E1, Bluetooth L6K_E1).
 * Voltages: the *-config minimums, equal for both radios. Modes (7 = HPM): the LDOs as both radios' DT loads pick (io12/aon load
 * 30 mA = the mode threshold 30 mA -> HPM; WujiBt.cpp voted 7 on apfs-112/115/118, pudding's 5 = OPM on apfs-107..117 both brought
 * the chip up), S7F_E0 7 as WujiWifi.c (apfs-107..117), the other SMPSs no mode (neither radio sent one; the DT lists none). Order:
 * WujiWifi.c's (pudding_wifi.c's CNSS vreg order), voltage then mode then enable, one request each (Linux qcom-rpmh-regulator, sheng). */
#include <stdbool.h>
#include <stdint.h>
#include <sys/errno.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include "WujiLog.h"
#include "WujiWcnPower.h"
#include "Sm8850Platform/Sm8850Rpmh.h"

#define WCN_CONST __attribute__((section("__DATA_CONST,__const")))
#define WLAN (1u << WUJI_WCN_WLAN)
#define BT   (1u << WUJI_WCN_BLUETOOTH)

struct wcn_vote { char name[8]; uint16_t mv; uint8_t mode; uint8_t radios; };   /* mv 0: a clock (enable only) */
static const struct wcn_vote wcn_votes[] WCN_CONST = {
    {"L3G_E0", 1200, 7, WLAN | BT}, {"L3K_E1", 1200, 7, WLAN}, {"L2G_E0", 1800, 7, WLAN | BT}, {"S2J_E1", 892, 0, WLAN | BT},
    {"S8F_E0", 1876, 0, WLAN | BT}, {"S7F_E0", 1328, 7, WLAN | BT}, {"S1J_E1", 892, 0, WLAN | BT}, {"L6K_E1", 1800, 7, BT},
    {"C1A_E0", 0, 0, WLAN | BT},
};
#define WCN_VOTES (sizeof(wcn_votes) / sizeof(wcn_votes[0]))
static const char wcn_radio_names[2][5] WCN_CONST = {"wlan", "bt"};

struct wcn_owner { IOLock *lock; unsigned owners; uint32_t voted; };
static struct wcn_owner *wcn;

static struct wcn_owner *
wcn_get(void)
{
	struct wcn_owner *o = __atomic_load_n(&wcn, __ATOMIC_ACQUIRE);
	if (o) return o;
	struct wcn_owner *candidate = IOMallocZeroData(sizeof(*candidate));
	if (!candidate) return NULL;
	candidate->lock = IOLockAlloc();
	if (!candidate->lock) {IOFreeData(candidate, sizeof(*candidate)); return NULL;}
	if (__atomic_compare_exchange_n(&wcn, &o, candidate, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return candidate;
	IOLockFree(candidate->lock);
	IOFreeData(candidate, sizeof(*candidate));
	return o;
}

static int
wcn_vote(unsigned i, bool on)
{
	char name[9] = {0};
	for (unsigned c = 0; c < 8; c++) name[c] = wcn_votes[i].name[c];
	if (!on || !wcn_votes[i].mv) return wuji_rpmh_vrm_enable(name, on ? 1u : 0u);
	return wuji_rpmh_vrm_on(name, wcn_votes[i].mv, wcn_votes[i].mode);
}

/* Off in reverse order: every vote in mask that no remaining owner needs. Returns the first error. */
static int
wcn_release_locked(struct wcn_owner *o, uint32_t mask, unsigned remaining)
{
	int first = 0;
	for (unsigned i = WCN_VOTES; i-- > 0;) {
		if (!(mask & o->voted & (1u << i)) || (wcn_votes[i].radios & remaining)) continue;
		const int err = wcn_vote(i, false);
		if (err) {if (!first) first = err; continue;}
		o->voted &= ~(1u << i);
	}
	return first;
}

int
wuji_wcn_power_get(unsigned radio)
{
	if (radio > WUJI_WCN_BLUETOOTH) return EINVAL;
	struct wcn_owner *o = wcn_get();
	if (!o) return ENOMEM;
	IOLockLock(o->lock);
	const unsigned bit = 1u << radio;
	if (o->owners & bit) {IOLockUnlock(o->lock); return 0;}
	uint32_t mine = 0;
	unsigned already = 0;
	int err = 0;
	for (unsigned i = 0; i < WCN_VOTES && !err; i++) {
		if (!(wcn_votes[i].radios & bit)) continue;
		if (o->voted & (1u << i)) {already++; continue;}
		err = wcn_vote(i, true);
		if (!err) {o->voted |= 1u << i; mine |= 1u << i;}
	}
	if (err) (void)wcn_release_locked(o, mine, o->owners);   /* what this call turned on, unless another owner needs it */
	else o->owners |= bit;
	const unsigned owners = o->owners;
	const uint32_t voted = o->voted;
	IOLockUnlock(o->lock);
	WUJI_LOG("wuji wcn: %s get -> %d: voted %#x (%u new, %u already on), owners %#x\n", wcn_radio_names[radio], err, voted,
	    (unsigned)__builtin_popcount(mine), already, owners);
	return err ? EIO : 0;
}

int
wuji_wcn_power_put(unsigned radio)
{
	if (radio > WUJI_WCN_BLUETOOTH) return EINVAL;
	struct wcn_owner *o = wcn_get();
	if (!o) return ENOMEM;
	IOLockLock(o->lock);
	const unsigned bit = 1u << radio;
	int err = 0;
	if (o->owners & bit) {
		err = wcn_release_locked(o, ~0u, o->owners & ~bit);
		if (!err) o->owners &= ~bit;   /* sheng: an owner whose release failed keeps its vote */
	}
	const unsigned owners = o->owners;
	const uint32_t voted = o->voted;
	IOLockUnlock(o->lock);
	WUJI_LOG("wuji wcn: %s put -> %d: voted %#x, owners %#x\n", wcn_radio_names[radio], err, voted, owners);
	return err ? EIO : 0;
}

unsigned
wuji_wcn_power_owners(void)
{
	struct wcn_owner *o = wcn_get();
	if (!o) return 0;
	IOLockLock(o->lock);
	const unsigned owners = o->owners;
	IOLockUnlock(o->lock);
	return owners;
}
