/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The thermal pressure level iPadOS gets from wuji's temperatures (wuji-f 0x800000): UniXNU-sheng 639d6a0 package/ThermalLevel.h
 * (the wire format of AppleSMCSensorDispatcher, the trip/hysteresis rule, the stale rule, the client counts, the boot log row) with
 * wuji's inputs, trips and iOS units, as data and arithmetic a host test can run (tests/wuji_thermallevel_host.c).
 * WujiThermalLevel.cpp is the service.
 *
 * iPadOS 27 (24A446) thermalmonitord reads it the way sheng found macOS's does: J820AP-Info.plist sets
 * generalProductConfig.usesSMCSensorExchange; -[SensorDispatcherHelper init] matches "AppleSMCSensorDispatcher", opens type 0 and
 * asks selectors 0 and 1 (60 bytes); a 1 s loop reads selector 2 (60 bytes) and hands a changed mTPL (not -1, not -12700) to
 * -[NotificationManager setThermalPressureLevelNotification:], which is notify_set_state + notify_post of
 * com.apple.system.thermalpressurelevel with no mapping. So the value is OSThermalPressureLevel in iOS units (OSThermalNotification.h,
 * not macOS): Nominal 0, Light 10, Moderate 20, Heavy 30, Trapping 40, Sleeping 50. sheng's 1..4 would read as nominal here.
 * Only mTPL is published; mTLL (the legacy level: backlight caps, app termination, restart) needs Apple's chassis model and is left
 * out, which the daemon reads as "no such key" (-1).
 *
 * wuji's inputs and trips (degrees Celsius, hysteresis in brackets): the hottest core of cpus 0-5 and of cpus 6-7, and the hottest
 * GPU sensor, as bsd/dev/wuji_cpu.c's thermal look last read them (0077 wuji_cpu_thermal_now, every ~100 ms; nothing here touches
 * the sensors), plus sheng's battery pack input unchanged. sheng's charger input (battmgr battery property 10) is shown but not used:
 * on wuji's Qualcomm battery-manager numbering it is BATT_CHG_CTRL_LIM (Linux qcom_battmgr.c), the charge-current limit level the
 * host's thermal service writes, not a temperature. iPadOS never writes it, so it can only hold what Android left there (never read
 * on wuji yet) and would pin the level for the whole boot. Its trips are out of reach until a boot shows what it reads.
 *   CPU cores  95 (5) moderate: wuji_cpu's step-down (perf B1 P5)   105 (5) heavy: DT thermal-hal   112 (4) trapping: wuji_cpu pause
 *   GPU        95 (5) moderate: wuji_cpu's GPU cap                   105 (5) heavy: DT gpuss tj        no trapping trip
 *   battery    42 (1.5)  45 (1.5)  48 (1.5)  (sheng's)     charger: shown only (sheng's 8/12/15 not used, see above)
 * Sleeping is never sent (wuji has no platform sleep). The value published is capped at WUJI_THERMAL_IOS_CAP: 30 (Heavy) for the
 * first boot, since Trapping on iOS may raise SpringBoard's thermal UI, which is not checked in the binaries; wuji_cpu pauses at
 * 112 C by itself anyway. */
#ifndef WUJI_THERMAL_LEVEL_H
#define WUJI_THERMAL_LEVEL_H
#include <stdint.h>
#include <stdarg.h>
#ifdef KERNEL
#include <libkern/libkern.h>
#else
#include <stdio.h>
#endif

#define WUJI_F_THERMAL_LEVEL 0x00800000u     /* b11: publish the service (wuji-f bit; free in this tree, porting.toml) */
#define WUJI_THERMAL_IOS_CAP 30u             /* b11 first boot: Heavy at most; 40 only after a boot shows no thermal UI */

#ifndef WUJI_THERMAL_RO_CONST
#ifdef __APPLE__
#define WUJI_THERMAL_RO_CONST __attribute__((section("__DATA_CONST,__const")))
#else
#define WUJI_THERMAL_RO_CONST
#endif
#endif

enum {WUJI_THERMAL_NONE = INT32_MIN};       /* no reading */

/* The service's selectors and sizes (sheng's, Apple's). */
enum {
    THERMAL_LEVEL_SEL_COUNT = 0, THERMAL_LEVEL_SEL_KEYS = 1, THERMAL_LEVEL_SEL_VALUES = 2, THERMAL_LEVEL_SEL_WRITE = 3,
    THERMAL_LEVEL_SELECTORS = 4,
    THERMAL_LEVEL_SLOTS = 15,
    THERMAL_LEVEL_ARRAY_BYTES = 4 * THERMAL_LEVEL_SLOTS,
    THERMAL_LEVEL_WRITE_BYTES = 88,
    THERMAL_LEVEL_WRITE_PAIRS = 5,
    THERMAL_LEVEL_KEYS = 1
};
#define THERMAL_LEVEL_KEY_MTPL 0x6d54504cu      /* 'mTPL' */
#define THERMAL_LEVEL_ENTITLEMENT "com.apple.private.smcsensor.user-access"

/* sheng's level ladder; the published value is wuji_thermal_ios_value(level). */
enum {THERMAL_LEVEL_NOMINAL = 0, THERMAL_LEVEL_MODERATE = 1, THERMAL_LEVEL_HEAVY = 2, THERMAL_LEVEL_TRAPPING = 3};
static const char *const wuji_thermal_level_name[4] = {"nominal", "moderate", "heavy", "trapping"};

/* iOS units (OSThermalNotification.h, non-macOS): moderate 20, heavy 30, trapping 40 (Light 10 is unused, as sheng's macOS mapping has
 * no equivalent), capped at WUJI_THERMAL_IOS_CAP. */
static inline unsigned wuji_thermal_ios_value(unsigned level)
{
    const unsigned value = level ? 10u * (level + 1u) : 0u;
    return value > WUJI_THERMAL_IOS_CAP ? WUJI_THERMAL_IOS_CAP : value;
}

/* Inputs. The first three come from wuji_cpu_thermal_now (tenths of a degree there, millidegrees here). */
enum {
    WUJI_THERMAL_IN_CPU0 = 0, WUJI_THERMAL_IN_CPU6 = 1, WUJI_THERMAL_IN_GPU = 2, WUJI_THERMAL_IN_BATT = 3, WUJI_THERMAL_IN_CHG = 4,
    WUJI_THERMAL_INPUTS = 5, WUJI_THERMAL_SOC_INPUTS = 3,
    THERMAL_LEVEL_TRIPS = 3, THERMAL_LEVEL_STALE_ROUNDS = 3
};
static const char *const wuji_thermal_input_name[WUJI_THERMAL_INPUTS] = {"cpu0-5", "cpu6-7", "gpu", "batt", "chg"};
struct thermal_level_trip {int32_t mc, hysteresis_mc;};
static const struct thermal_level_trip wuji_thermal_trips[WUJI_THERMAL_INPUTS][THERMAL_LEVEL_TRIPS] WUJI_THERMAL_RO_CONST = {
    {{95000, 5000}, {105000, 5000}, {112000, 4000}},
    {{95000, 5000}, {105000, 5000}, {112000, 4000}},
    {{95000, 5000}, {105000, 5000}, {INT32_MAX, 0}},
    {{42000, 1500}, {45000, 1500}, {48000, 1500}},
    {{INT32_MAX, 0}, {INT32_MAX, 0}, {INT32_MAX, 0}},   /* charger: shown only (sheng's 8 (2), 12 (2), 15 (2); see the file comment) */
};

/* sheng's rule for one input: the trip points crossed, given how many were crossed before. A trip is crossed at its temperature and
 * stays crossed until the reading is below it less the hysteresis; an input without a reading counts as nominal and forgets. */
static inline unsigned thermal_level_input(unsigned crossed, int32_t mc, const struct thermal_level_trip *trips)
{
    unsigned level = 0;
    if (mc == WUJI_THERMAL_NONE) return 0;
    for (unsigned t = 0; t < THERMAL_LEVEL_TRIPS; ++t) {
        const int32_t threshold = crossed > t ? trips[t].mc - trips[t].hysteresis_mc : trips[t].mc;
        if (mc < threshold) break;
        level = t + 1;
    }
    return level;
}

struct wuji_thermal_state {
    uint8_t crossed[WUJI_THERMAL_INPUTS];
    int32_t mc[WUJI_THERMAL_INPUTS];            /* the readings the level was made from; WUJI_THERMAL_NONE: not used */
    uint8_t level, highest;                     /* now, and the highest since start (sheng's ladder) */
    uint32_t rounds, changes;                   /* levels computed, and how often the level changed */
    uint32_t last_looks, same_looks, stale;     /* wuji_cpu's look count, rounds it has not moved, rounds without SoC readings */
};
static inline void wuji_thermal_init(struct wuji_thermal_state *s)
{
    for (unsigned i = 0; i < WUJI_THERMAL_INPUTS; ++i) {s->crossed[i] = 0; s->mc[i] = WUJI_THERMAL_NONE;}
    s->level = s->highest = 0;
    s->rounds = s->changes = s->last_looks = s->same_looks = s->stale = 0;
}

/* wuji_cpu_thermal_now's tenths, INT32_MIN for none, as millidegrees. */
static inline int32_t wuji_thermal_mc_from_tenths(int32_t tenths)
{
    if (tenths == INT32_MIN || tenths < -400 || tenths > 2047) return WUJI_THERMAL_NONE;
    return tenths * 100;
}
/* sheng's battery input: native_battery_stats[0] (stage, >= 3: the channel is up), [5] (flags; bit 0 present), [4] (0.01 C). */
static inline int32_t wuji_thermal_batt_mc(int32_t stage, int32_t flags, int32_t temp_c100)
{
    if (stage < 3 || !(flags & 1) || temp_c100 == 0 || temp_c100 < -4000 || temp_c100 > 9000) return WUJI_THERMAL_NONE;
    return temp_c100 * 10;
}
/* sheng's charger input: native_charger_stats[10] (battmgr property 10, -1 unread), for the log only. A level the trips can never reach. */
static inline int32_t wuji_thermal_charger(int32_t level)
{
    return level >= 0 && level < 256 ? level : WUJI_THERMAL_NONE;
}

/* A new level. soc[] in millidegrees (WUJI_THERMAL_NONE: none), looks = wuji_cpu_thermal_now[3]: 0 means the thermal look never ran,
 * and a count that has not moved for THERMAL_LEVEL_STALE_ROUNDS calls in a row means the readings are old; the SoC inputs are then
 * not used (sheng's stale rule). The battery counts whenever it has a reading; the charger is only recorded. Returns the level (0..3). */
static inline unsigned wuji_thermal_step(struct wuji_thermal_state *s, const int32_t soc[WUJI_THERMAL_SOC_INPUTS], uint32_t looks,
                                         int32_t batt_mc, int32_t charger)
{
    if (s->rounds && looks == s->last_looks) {
        if (s->same_looks < THERMAL_LEVEL_STALE_ROUNDS) s->same_looks++;
    } else s->same_looks = 0;
    s->last_looks = looks;
    const int usable = looks != 0 && s->same_looks < THERMAL_LEVEL_STALE_ROUNDS;
    unsigned level = 0;
    for (unsigned i = 0; i < WUJI_THERMAL_INPUTS; ++i) {
        int32_t mc = i < WUJI_THERMAL_SOC_INPUTS ? (usable ? soc[i] : WUJI_THERMAL_NONE) : i == WUJI_THERMAL_IN_BATT ? batt_mc : charger;
        s->mc[i] = mc;
        s->crossed[i] = (uint8_t)thermal_level_input(s->crossed[i], mc, wuji_thermal_trips[i]);
        if (s->crossed[i] > level) level = s->crossed[i];
    }
    if (!usable) s->stale++;
    if (level != s->level) s->changes++;
    if (level > s->highest) s->highest = (uint8_t)level;
    s->level = (uint8_t)level;
    s->rounds++;
    return level;
}

/* The answers of selectors 1 and 2 (sheng's): the key codes, and the values in the same order. */
static inline void thermal_level_fill_keys(uint32_t out[THERMAL_LEVEL_SLOTS])
{
    for (unsigned i = 0; i < THERMAL_LEVEL_SLOTS; ++i) out[i] = 0;
    out[0] = THERMAL_LEVEL_KEY_MTPL;
}
static inline void thermal_level_fill_values(uint32_t out[THERMAL_LEVEL_SLOTS], unsigned level)
{
    for (unsigned i = 0; i < THERMAL_LEVEL_SLOTS; ++i) out[i] = 0;
    out[0] = wuji_thermal_ios_value(level);
}

/* What the clients did, for the row (sheng's, verbatim). */
enum {THERMAL_LEVEL_CLIENTS = 4, THERMAL_LEVEL_WRITTEN = 4};
struct thermal_level_use {
    uint32_t opens, refused, closes;
    struct {int32_t pid; uint32_t reads;} client[THERMAL_LEVEL_CLIENTS];
    uint32_t other_reads;
    uint32_t counts, lists;
    uint32_t writes, write_keys, bad_writes;
    uint32_t written[THERMAL_LEVEL_WRITTEN];
    uint32_t unsupported, last_unsupported;
};
static inline void thermal_level_use_read(struct thermal_level_use *u, int32_t pid)
{
    for (unsigned i = 0; i < THERMAL_LEVEL_CLIENTS; ++i) {
        if (u->client[i].reads && u->client[i].pid != pid) continue;
        u->client[i].pid = pid;
        u->client[i].reads++;
        return;
    }
    u->other_reads++;
}
static inline uint32_t thermal_level_use_reads(const struct thermal_level_use *u)
{
    uint32_t n = u->other_reads;
    for (unsigned i = 0; i < THERMAL_LEVEL_CLIENTS; ++i) n += u->client[i].reads;
    return n;
}
static inline int thermal_level_use_write(struct thermal_level_use *u, const uint8_t *request)
{
    const unsigned pairs = request[0];
    u->writes++;
    if (pairs > THERMAL_LEVEL_WRITE_PAIRS) {u->bad_writes++; return 0;}
    for (unsigned p = 0; p < pairs; ++p) {
        const uint8_t *at = request + 8 + 16 * p;
        const uint32_t key = (uint32_t)at[0] | (uint32_t)at[1] << 8 | (uint32_t)at[2] << 16 | (uint32_t)at[3] << 24;
        unsigned known = 0;
        u->write_keys++;
        for (unsigned i = 0; i < THERMAL_LEVEL_WRITTEN; ++i) known |= u->written[i] == key;
        if (known) continue;
        for (unsigned i = THERMAL_LEVEL_WRITTEN - 1; i > 0; --i) u->written[i] = u->written[i - 1];
        u->written[0] = key;
    }
    return 1;
}

/* The row's text helpers (sheng ThermalProbe.h thermal_put / thermal_put_degrees). */
static inline unsigned wuji_thermal_put(char *row, unsigned n, unsigned size, const char *format, ...) __attribute__((format(printf, 4, 5)));
static inline unsigned wuji_thermal_put(char *row, unsigned n, unsigned size, const char *format, ...)
{
    if (n + 1 >= size) return n;
    va_list arguments;
    va_start(arguments, format);
    const int written = vsnprintf(row + n, size - n, format, arguments);
    va_end(arguments);
    if (written < 0) return n;
    return (unsigned)written >= size - n ? size - 1 : n + (unsigned)written;
}
/* "45.3" for 45300 millidegrees (the charger input as a plain number), "-" for no reading. */
static inline unsigned wuji_thermal_put_input(char *row, unsigned n, unsigned size, unsigned input, int32_t mc)
{
    static const char fmt_none[] WUJI_THERMAL_RO_CONST = "-";
    static const char fmt_level[] WUJI_THERMAL_RO_CONST = "%d";
    static const char fmt_degrees[] WUJI_THERMAL_RO_CONST = "%s%d.%d";
    if (mc == WUJI_THERMAL_NONE) return wuji_thermal_put(row, n, size, fmt_none);
    if (input == WUJI_THERMAL_IN_CHG) return wuji_thermal_put(row, n, size, fmt_level, mc);
    const int32_t tenths = mc / 100, magnitude = tenths < 0 ? -tenths : tenths;
    return wuji_thermal_put(row, n, size, fmt_degrees, tenths < 0 ? fmt_none : "", magnitude / 10, magnitude % 10);
}
/* "<name> <reading>" for every input. */
static inline unsigned wuji_thermal_put_inputs(char *row, unsigned n, unsigned size, const struct wuji_thermal_state *s)
{
    static const char fmt_name[] WUJI_THERMAL_RO_CONST = " %s ";
    for (unsigned i = 0; i < WUJI_THERMAL_INPUTS; ++i) {
        n = wuji_thermal_put(row, n, size, fmt_name, wuji_thermal_input_name[i]);
        n = wuji_thermal_put_input(row, n, size, i, s->mc[i]);
    }
    return n;
}
static inline unsigned thermal_level_put_key(char *row, unsigned n, unsigned size, uint32_t key)
{
    static const char fmt_key[] WUJI_THERMAL_RO_CONST = " %s";
    char text[5];
    for (unsigned i = 0; i < 4; ++i) {
        const unsigned c = key >> (24 - 8 * i) & 0xff;
        text[i] = c > 0x20 && c < 0x7f ? (char)c : '?';
    }
    text[4] = 0;
    return wuji_thermal_put(row, n, size, fmt_key, text);
}

/* [thermal level] st=<state> level=<n> <name> mTPL <iOS value> from cpu0-5 <t> cpu6-7 <t> gpu <t> batt <t> chg <n> | n=<levels> high=<highest>
 * chg=<changes> stale=<rounds without SoC readings> | open <opens>/<refused>/<closes> | reads <pid>:<reads> ... +<more> | count <sel 0>
 * list <sel 1> | write <requests>/<keys>/<bad> <keys written> | other <unsupported>/<last>
 * state: 1 published; -1 the kernel has no wuji_cpu_thermal_now (0077); -2 no memory; -3 the service did not attach or start; -10, -11 the
 * classes did not register; -12 a class of that name exists already. */
static inline unsigned thermal_level_row(char *row, unsigned size, int state, const struct wuji_thermal_state *s,
                                         const struct thermal_level_use *u)
{
    static const char fmt_head[] WUJI_THERMAL_RO_CONST = "[thermal level] st=%d level=%u %s mTPL %u from";
    static const char fmt_stats[] WUJI_THERMAL_RO_CONST = " | n=%u high=%u chg=%u stale=%u | open %u/%u/%u | reads";
    static const char fmt_client[] WUJI_THERMAL_RO_CONST = " %d:%u";
    static const char fmt_counts[] WUJI_THERMAL_RO_CONST = " +%u | count %u list %u | write %u/%u/%u";
    static const char fmt_other[] WUJI_THERMAL_RO_CONST = " | other %u/%u";
    unsigned n = wuji_thermal_put(row, 0, size, fmt_head, state, s->level, s->level < 4 ? wuji_thermal_level_name[s->level] : "?",
                                  wuji_thermal_ios_value(s->level));
    n = wuji_thermal_put_inputs(row, n, size, s);
    n = wuji_thermal_put(row, n, size, fmt_stats, s->rounds, s->highest, s->changes, s->stale, u->opens, u->refused, u->closes);
    for (unsigned i = 0; i < THERMAL_LEVEL_CLIENTS; ++i)
        if (u->client[i].reads) n = wuji_thermal_put(row, n, size, fmt_client, u->client[i].pid, u->client[i].reads);
    n = wuji_thermal_put(row, n, size, fmt_counts, u->other_reads, u->counts, u->lists, u->writes, u->write_keys, u->bad_writes);
    for (unsigned i = 0; i < THERMAL_LEVEL_WRITTEN; ++i)
        if (u->written[i]) n = thermal_level_put_key(row, n, size, u->written[i]);
    return wuji_thermal_put(row, n, size, fmt_other, u->unsupported, u->last_unsupported);
}
#endif
