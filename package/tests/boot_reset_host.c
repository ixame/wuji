// Adapted from Sheng. Preload channel responses to avoid host scheduling races.
#include <assert.h>
#include <string.h>
#include "../BootResetCore.h"

static volatile uint32_t core[0x3000 / 4], cnfg[0x4000 / 4];
static volatile uint32_t obs[0x8000 / 4];          // EE 0 observer channels
static volatile uint32_t chn[0x1000 * 64 / 4];     // read/write channels of APIDs 0..63
static void setup(uint32_t version, int apids) {
  memset((void *)core, 0, sizeof core); memset((void *)cnfg, 0, sizeof cnfg); memset((void *)obs, 0, sizeof obs); memset((void *)chn, 0, sizeof chn);
  core[0] = version; core[BR_FEATURES / 4] = (uint32_t)apids;
  // APID 5: decoy for the SDAM PPID owned by EE 1; APID 7: the real one (EE 0); APID 9: a second decoy owned by EE 2; others unrelated.
  core[(BR_APID_MAP + 4 * 3) / 4] = (0x070u << 8) | 1; cnfg[3] = 0;
  core[(BR_APID_MAP + 4 * 5) / 4] = (BR_SDAM_PPID << 8) | 1; cnfg[5] = 1;
  core[(BR_APID_MAP + 4 * 7) / 4] = (BR_SDAM_PPID << 8) | 1 | (1u << 24); cnfg[7] = 0;
  core[(BR_APID_MAP + 4 * 9) / 4] = (BR_SDAM_PPID << 8) | 1; cnfg[9] = 2;
}

int main(void) {
  struct br_arbiter a = {core, cnfg, 0};
  struct br_found f;
  uint8_t before = 0, after = 0;

  setup(0x70000000u, 40);
  assert(br_find(&a, &f) == 0 && f.apid == 7 && f.owner == 0 && f.version == 0x70000000u && f.apids == 40);
  setup(0x60000000u, 40); assert(br_find(&a, &f) == 1);          // older arbiter layout: refused
  setup(0x80000000u, 40); assert(br_find(&a, &f) == 1);          // newer: refused
  setup(0x70000000u, 0);  assert(br_find(&a, &f) == 2);
  setup(0x70000000u, 40); core[(BR_APID_MAP + 4 * 7) / 4] = 0; assert(br_find(&a, &f) == 0 && f.apid == 5 && f.owner == 1);   // only decoys left: found, but not owned by EE 0 (the caller refuses)
  setup(0x70000000u, 40); core[(BR_APID_MAP + 4 * 7) / 4] = 0; core[(BR_APID_MAP + 4 * 5) / 4] = 0; core[(BR_APID_MAP + 4 * 9) / 4] = 0; assert(br_find(&a, &f) == 3);
  a.ee = 1; setup(0x70000000u, 40); assert(br_find(&a, &f) == 0 && f.apid == 5 && f.owner == 1); a.ee = 0;     // the EE's own mapping wins

  setup(0x70000000u, 40); assert(br_find(&a, &f) == 0);
  volatile uint32_t *r = obs + BR_OBS_APID_STRIDE * f.apid / 4;
  volatile uint32_t *w = chn + BR_CHNL_APID_STRIDE * f.apid / 4;
#define SET() br_set_bootloader(obs, chn, &a, f.apid, &before, &after)
  assert(SET() == 11);
  r[BR_STATUS / 4] = BR_STATUS_DONE | 2;
  assert(SET() == 12);
  r[BR_STATUS / 4] = BR_STATUS_DONE;
  r[BR_RDATA0 / 4] = 3;
  assert(SET() == 21);
  w[BR_STATUS / 4] = BR_STATUS_DONE | 4;
  assert(SET() == 22);
  w[BR_STATUS / 4] = BR_STATUS_DONE;
  assert(SET() == 40 && before == 3 && after == 3);
  assert(w[BR_WDATA0 / 4] == 5 && w[BR_CMD / 4] == br_cmd(BR_OP_EXT_WRITEL, BR_REBOOT_CELL, 0));
  assert(chn[BR_CHNL_APID_STRIDE * 5 / 4 + BR_CMD / 4] == 0);
  r[BR_RDATA0 / 4] = 4;
  assert(SET() == 0 && before == 4 && after == 4 && w[BR_WDATA0 / 4] == 4);
  return 0;
}
