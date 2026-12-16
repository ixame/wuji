// Host test of WujiThermalLevel.h (UniXNU-sheng tests/thermallevel_host.c adapted): wuji's trips with their hysteresis, iOS units and
// the first-boot cap, unreadable and stale readings, battery and charger inputs, the service's answers and the boot log row.
// cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -o /tmp/wtl package/tests/wuji_thermallevel_host.c && /tmp/wtl
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../WujiThermalLevel.h"

#define N WUJI_THERMAL_NONE

static uint32_t looks;
// One step with wuji_cpu's look count moving, as the governor thread's does.
static unsigned step(struct wuji_thermal_state *s, int32_t cpu0, int32_t cpu6, int32_t gpu, int32_t batt, int32_t chg) {
  const int32_t soc[WUJI_THERMAL_SOC_INPUTS] = {cpu0, cpu6, gpu};
  return wuji_thermal_step(s, soc, ++looks, batt, chg);
}

static void test_units(void) {
  assert(wuji_thermal_ios_value(THERMAL_LEVEL_NOMINAL) == 0);
  assert(wuji_thermal_ios_value(THERMAL_LEVEL_MODERATE) == 20);
  assert(wuji_thermal_ios_value(THERMAL_LEVEL_HEAVY) == 30);
  assert(wuji_thermal_ios_value(THERMAL_LEVEL_TRAPPING) == (WUJI_THERMAL_IOS_CAP < 40 ? WUJI_THERMAL_IOS_CAP : 40));
  assert(WUJI_THERMAL_IOS_CAP == 30);                      // b11 first boot: never 40, never 50
  for (unsigned l = 0; l < 8; ++l) assert(wuji_thermal_ios_value(l) <= 30 && wuji_thermal_ios_value(l) != 50);
  assert(wuji_thermal_mc_from_tenths(INT32_MIN) == N && wuji_thermal_mc_from_tenths(953) == 95300);
  assert(wuji_thermal_mc_from_tenths(-401) == N && wuji_thermal_mc_from_tenths(2048) == N);
  assert(wuji_thermal_batt_mc(4, 1, 2570) == 25700 && wuji_thermal_batt_mc(2, 1, 2570) == N && wuji_thermal_batt_mc(4, 0, 2570) == N);
  assert(wuji_thermal_batt_mc(4, 1, 0) == N && wuji_thermal_charger(-1) == N && wuji_thermal_charger(0) == 0);
  assert(wuji_thermal_charger(255) == 255 && wuji_thermal_charger(256) == N && wuji_thermal_charger(INT32_MAX) == N);
}

static void test_input(void) {
  const struct thermal_level_trip *cpu = wuji_thermal_trips[WUJI_THERMAL_IN_CPU0], *gpu = wuji_thermal_trips[WUJI_THERMAL_IN_GPU];
  assert(thermal_level_input(0, 94900, cpu) == 0 && thermal_level_input(0, 95000, cpu) == 1);
  assert(thermal_level_input(0, 104900, cpu) == 1 && thermal_level_input(0, 105000, cpu) == 2);
  assert(thermal_level_input(0, 111900, cpu) == 2 && thermal_level_input(0, 112000, cpu) == 3);
  assert(thermal_level_input(0, 204700, cpu) == 3);
  // hysteresis: 5, 5, 4
  assert(thermal_level_input(1, 90000, cpu) == 1 && thermal_level_input(1, 89900, cpu) == 0);
  assert(thermal_level_input(2, 100000, cpu) == 2 && thermal_level_input(2, 99900, cpu) == 1);
  assert(thermal_level_input(3, 108000, cpu) == 3 && thermal_level_input(3, 107900, cpu) == 2);
  // the GPU has no trapping trip
  assert(thermal_level_input(0, 95000, gpu) == 1 && thermal_level_input(0, 105000, gpu) == 2);
  assert(thermal_level_input(0, 204700, gpu) == 2 && thermal_level_input(2, 204700, gpu) == 2);
  for (unsigned crossed = 0; crossed <= 3; ++crossed) assert(thermal_level_input(crossed, N, cpu) == 0);
}

static void test_levels(void) {
  struct wuji_thermal_state s;
  wuji_thermal_init(&s);
  assert(step(&s, 45000, 40000, 38000, 25700, 0) == THERMAL_LEVEL_NOMINAL && s.changes == 0);
  // the launch storm after P5: 95-100 C on the little cores is moderate, and stays so through the hysteresis
  assert(step(&s, 96400, 88000, 71200, 25700, 0) == THERMAL_LEVEL_MODERATE && s.changes == 1);
  assert(step(&s, 92000, 88000, 71200, 25700, 0) == THERMAL_LEVEL_MODERATE);
  assert(step(&s, 105100, 88000, 71200, 25700, 0) == THERMAL_LEVEL_HEAVY);
  assert(step(&s, 100000, 88000, 71200, 25700, 0) == THERMAL_LEVEL_HEAVY);
  assert(step(&s, 99000, 88000, 71200, 25700, 0) == THERMAL_LEVEL_MODERATE);
  assert(step(&s, 89000, 88000, 71200, 25700, 0) == THERMAL_LEVEL_NOMINAL);
  // big cores and the GPU decide as well
  assert(step(&s, 60000, 112500, 50000, 25700, 0) == THERMAL_LEVEL_TRAPPING);
  assert(step(&s, 60000, 60000, 106000, 25700, 0) == THERMAL_LEVEL_HEAVY);
  assert(step(&s, 60000, 60000, 60000, 25700, 0) == THERMAL_LEVEL_NOMINAL);
  // the battery, sheng's trips; the charger (BATT_CHG_CTRL_LIM on wuji) is recorded but never raises the level
  assert(step(&s, 60000, 60000, 60000, 42000, 0) == THERMAL_LEVEL_MODERATE);
  assert(step(&s, 60000, 60000, 60000, 40600, 0) == THERMAL_LEVEL_MODERATE);
  assert(step(&s, 60000, 60000, 60000, 40400, 0) == THERMAL_LEVEL_NOMINAL);
  assert(step(&s, 60000, 60000, 60000, 25700, 12) == THERMAL_LEVEL_NOMINAL && s.mc[WUJI_THERMAL_IN_CHG] == 12);
  assert(step(&s, 60000, 60000, 60000, 25700, 255) == THERMAL_LEVEL_NOMINAL);
  assert(step(&s, 60000, 60000, 60000, N, N) == THERMAL_LEVEL_NOMINAL);
  assert(s.highest == THERMAL_LEVEL_TRAPPING);
  // a sensor without a reading lets go of its level at once
  assert(step(&s, 106000, 60000, 60000, N, N) == THERMAL_LEVEL_HEAVY);
  assert(step(&s, N, 60000, 60000, N, N) == THERMAL_LEVEL_NOMINAL && s.crossed[0] == 0);
}

static void test_stale(void) {
  struct wuji_thermal_state s;
  wuji_thermal_init(&s);
  const int32_t hot[3] = {106000, 60000, 60000};
  // the thermal look never ran: no SoC input at all
  assert(wuji_thermal_step(&s, hot, 0, N, N) == THERMAL_LEVEL_NOMINAL && s.stale == 1);
  // a count that stops moving: used three more times, then not
  wuji_thermal_init(&s);
  assert(wuji_thermal_step(&s, hot, 7, N, N) == THERMAL_LEVEL_HEAVY);
  assert(wuji_thermal_step(&s, hot, 7, N, N) == THERMAL_LEVEL_HEAVY);
  assert(wuji_thermal_step(&s, hot, 7, N, N) == THERMAL_LEVEL_HEAVY);
  assert(wuji_thermal_step(&s, hot, 7, N, N) == THERMAL_LEVEL_NOMINAL && s.stale == 1 && s.mc[0] == N);
  // the battery still counts while the SoC readings are old
  assert(wuji_thermal_step(&s, hot, 7, 45500, N) == THERMAL_LEVEL_HEAVY);
  // a moving count brings them back
  assert(wuji_thermal_step(&s, hot, 8, N, N) == THERMAL_LEVEL_HEAVY && s.mc[0] == 106000);
}

static void test_answers(void) {
  uint32_t out[THERMAL_LEVEL_SLOTS];
  thermal_level_fill_keys(out);
  assert(out[0] == 0x6d54504cu && out[1] == 0 && out[14] == 0);
  thermal_level_fill_values(out, THERMAL_LEVEL_TRAPPING);
  assert(out[0] == 30 && out[1] == 0);
  thermal_level_fill_values(out, THERMAL_LEVEL_MODERATE);
  assert(out[0] == 20);
  struct thermal_level_use u;
  memset(&u, 0, sizeof u);
  thermal_level_use_read(&u, 140);
  thermal_level_use_read(&u, 140);
  thermal_level_use_read(&u, 200);
  assert(u.client[0].pid == 140 && u.client[0].reads == 2 && u.client[1].reads == 1 && thermal_level_use_reads(&u) == 3);
  uint8_t request[THERMAL_LEVEL_WRITE_BYTES] = {1};
  memcpy(request + 8, "LPTm", 4);
  assert(thermal_level_use_write(&u, request) && u.written[0] == 0x6d54504cu);
  request[0] = 6;
  assert(!thermal_level_use_write(&u, request) && u.bad_writes == 1);
}

static void test_row(void) {
  struct wuji_thermal_state s;
  struct thermal_level_use u;
  wuji_thermal_init(&s);
  memset(&u, 0, sizeof u);
  step(&s, 96400, 88000, 71200, 25700, 0);
  u.opens = 1;
  thermal_level_use_read(&u, 141);
  char row[400];
  const unsigned n = thermal_level_row(row, sizeof row, 1, &s, &u);
  assert(n == strlen(row));
  printf("%s\n", row);
  assert(!strcmp(row, "[thermal level] st=1 level=1 moderate mTPL 20 from cpu0-5 96.4 cpu6-7 88.0 gpu 71.2 batt 25.7 chg 0 | n=1 "
                      "high=1 chg=1 stale=0 | open 1/0/0 | reads 141:1 +0 | count 0 list 0 | write 0/0/0 | other 0/0"));
  char small[16];
  assert(thermal_level_row(small, sizeof small, 1, &s, &u) == sizeof small - 1 && strlen(small) == sizeof small - 1);
  char text[64];
  wuji_thermal_put_input(text, 0, sizeof text, WUJI_THERMAL_IN_CPU0, wuji_thermal_mc_from_tenths(-15));   // a negative reading
  assert(!strcmp(text, "-1.5"));
  wuji_thermal_put_input(text, 0, sizeof text, WUJI_THERMAL_IN_GPU, N);
  assert(!strcmp(text, "-"));
  wuji_thermal_put_input(text, 0, sizeof text, WUJI_THERMAL_IN_CHG, 12);
  assert(!strcmp(text, "12"));
}

int main(void) {
  test_units();
  test_input();
  test_levels();
  test_stale();
  test_answers();
  test_row();
  printf("wuji thermal level host test: ok\n");
  return 0;
}
