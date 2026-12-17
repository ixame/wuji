/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* wuji's motion and light sensors (wuji-f bit 0x40; nothing at all when the bit is clear).
 *
 * Where they are: not on any bus the application processor drives. wuji.dts has no accelerometer, gyroscope or light sensor under
 * any APPS I2C/I3C/SPI controller (their children are PMICs, amplifiers, the USB redriver, haptics, NFC, the touch controller); the
 * sensors sit on the sensor subsystem's own buses inside the audio DSP (reserved-memory adspslpi_region@a1400000: ADSP and SLPI
 * merged), and Android reaches them only through the DSP: the ADSP's IPC router edge declares the sensor service
 * ("qcom,adsp_qrtr ... qcom,no-wake-svc = <0x190>", QMI service 400, SNS_CLIENT), and the ADSP's FastRPC node has a compute bank
 * for the sensors static domain (compute-cb@3 pd-type = <0x03>, SENSORS_STATICPD, SMMU SID 0x1005) that Android's sscrpcd creates.
 *
 * So the chain is: ADSP PAS boot (adsp.mdt + adsp_dtb.mdt; not started on wuji yet: the bootloader leaves it off and the logs show no
 * ADSP) -> GLINK on the lpass edge -> IPCRTR + the service locator answering "msm/adsp/sensor_pd" (UniXNU-sheng AdspProbe.cpp,
 * QcomQrtr.c, ShengQrtr.c:22-25) -> the sensors static domain (FastRPC "sensorspd", and its remote file reads of the sensor registry)
 * -> QMI service 400 with protobuf requests (WujiSensorsCore.c) -> samples here -> a HID service for backboardd.
 *
 * This file is the last two software steps that can be written now: it waits for whoever owns the IPC router to hand it service 400
 * (wuji_sensors_attach / wuji_sensors_receive, both non-blocking and meant to run in the DSP thread's callbacks like ShengQrtr.c),
 * looks up the sensors, streams the accelerometer at 10 Hz (more when a client asks), the gyroscope and the magnetometer only while a
 * client wants them, gets the light level and the hall sensor's state (the cover's magnet) on change, keeps the newest samples in
 * wuji_sensors_* for the boot log, derives the device orientation, and passes every change to a sink (wuji_sensors_set_sink) for the
 * HID device that will publish it. */
#include <stdint.h>
#include <string.h>
#include <pexpert/pexpert.h>
#include "WujiLog.h"
#include "WujiSensorsCore.h"
#include "WujiSensors.h"

#define WUJI_F_SENSORS 0x40u
/* The hall sensor's state with the cover's magnet there. The DSP says 0 with the cover open (Android 1). */
#define WSN_HALL_CLOSED 1
static const char kWujiF[] __attribute__((section("__DATA_CONST,__const"))) = "wuji-f";

/* [0] stage (1 enabled, 2 attached, 3 accel SUID known, 4 accel streaming, negative: failure), [1] messages in, [2] bad messages,
 * [3] requests sent, [4] sends refused, [5] responses with an error, [6] SUID events, [7] accel samples, [8] light samples,
 * [9] orientation changes, [10] the last QMI result (result << 16 | error), [11] the last sample status, [12] unknown events */
volatile int32_t wuji_sensors_stats[16];
/* newest accelerometer sample in mm/s^2 in the display frame (x, y, z) and its count; newest light level in milli-lux */
volatile int32_t wuji_sensors_accel[4];
volatile int32_t wuji_sensors_lux_milli;
volatile uint32_t wuji_sensors_orientation;   /* WSN_ORIENT_* */
volatile int32_t wuji_sensors_cover = -1;
volatile int32_t wuji_sensors_motion[2][4];

enum {kAccel = WUJI_SENSOR_ACCEL, kLight = WUJI_SENSOR_LIGHT, kGyro = WUJI_SENSOR_GYRO, kHall = WUJI_SENSOR_HALL, kMag = WUJI_SENSOR_MAG,
      kFusion = WUJI_SENSOR_FUSION, kGravity = WUJI_SENSOR_GRAVITY, kGyroBias = WUJI_SENSOR_GYRO_BIAS,
      kSensors = WUJI_SENSORS};
typedef struct {
    char type[14];           /* the SEE data type, inline: no pointer (and so no fixup) in the constant table */
    uint8_t on_change;       /* 514 instead of a sample rate */
    uint8_t idle;            /* the rate step without a client: 0 off */
} SensorKind;
static const SensorKind kKinds[kSensors] __attribute__((section("__DATA_CONST,__const"))) = {
    {"accel", 0, 1}, {"ambient_light", 1, 0}, {"gyro", 0, 0}, {"hall", 1, 0}, {"mag", 0, 0},
    /* the DSP's own fusion of accelerometer and gyroscope; on only while a client wants the fused motion */
    {"game_rv", 0, 0}, {"gravity", 0, 0}, {"gyro_cal", 1, 0},
};
/* The rates asked of the DSP: the longest interval (microseconds) each step serves, and the rate as a float's bits. */
static const struct {uint32_t interval, rate;} kRates[] __attribute__((section("__DATA_CONST,__const"))) = {
    {0, 0}, {100000, 0x41200000u}, {40000, 0x41c80000u}, {20000, 0x42480000u}, {10000, 0x42c80000u}, {5000, 0x43480000u},   /* 10..200 Hz */
};
#define WSN_RATES (sizeof kRates / sizeof kRates[0])
/* The sensor frame -> display frame: rows of {source axis, sign}. Identity until the first hardware log (wuji_sensors_accel with the
 * tablet held portrait, home side down: y should read about +9807) shows the panel's rotation against the sensor. */
static const int8_t kAxisMap[3][2] __attribute__((section("__DATA_CONST,__const"))) = {{0, 1}, {1, 1}, {2, 1}};

static struct {
    uint8_t gate_read, enabled, attached, known[kSensors], streaming[kSensors];   /* streaming: 1 on change, else the rate step */
    uint8_t step[kSensors];                                                       /* the step the clients want */
    uint32_t interval[kSensors];                                                  /* and the interval itself, microseconds */
    struct {uint64_t last, next; int32_t v[WUJI_FUSION_VALUES];} grid[kSensors];                   /* DSP time: the last sample, the next one to pass on */
    uint64_t clock;                                                               /* mach_absolute_time - DSP time, the least delay seen */
    int32_t rate[3], bias[3], linear[3];                                          /* of the fusion: WUJI_FUSION_* units */
    uint64_t oriented;                                                            /* DSP time of the last sample the orientation used */
    uint16_t transaction;
    WsnSuid suid[kSensors];
    WsnOrientState orient;
    WujiSensorsSend send;
    void *send_context;
    WujiSensorsSink sink;
    void *sink_context;
    WujiSensorsSampleSink sample_sink[kSensors];
    void *sample_context[kSensors];
} gS;

/* 0 sent; -1 not built (length 0), no owner, or the owner's queue refused it */
static int sendMessage(const uint8_t *message, uint32_t length)
{
    const WujiSensorsSend send = __atomic_load_n(&gS.send, __ATOMIC_ACQUIRE);   // one load: detach may clear it
    if (!length || !send || send(gS.send_context, message, length)) {wuji_sensors_stats[4] = wuji_sensors_stats[4] + 1; return -1;}
    wuji_sensors_stats[3] = wuji_sensors_stats[3] + 1;
    return 0;
}

/* QMI transaction ids: never 0 (Linux's qmi_txn_init starts at 1, idr_alloc_cyclic(.., 1, U16_MAX)) */
static uint16_t nextTransaction(void)
{
    if (!++gS.transaction) gS.transaction = 1;
    return gS.transaction;
}

static uint8_t wantedStep(unsigned kind)
{
    uint8_t step = __atomic_load_n(&gS.step[kind], __ATOMIC_ACQUIRE);
    const uint8_t fusion = __atomic_load_n(&gS.step[kFusion], __ATOMIC_ACQUIRE);
    if (kind == kGyroBias) return fusion ? 1 : 0;
    if ((kind == kGyro || kind == kGravity) && fusion > step) step = fusion;
    return kKinds[kind].on_change ? 1 : step > kKinds[kind].idle ? step : kKinds[kind].idle;
}

/* Asks for what is wanted of a known sensor now; when the message is refused, the next call tries again. */
static void enableSensor(unsigned kind)
{
    uint8_t message[128];
    const uint8_t step = wantedStep(kind);
    if (step == gS.streaming[kind]) return;
    const uint32_t n = !step ? wsn_build_disable(message, sizeof message, nextTransaction(), &gS.suid[kind])
                       : kKinds[kind].on_change ? wsn_build_on_change(message, sizeof message, nextTransaction(), &gS.suid[kind])
                                                : wsn_build_stream(message, sizeof message, nextTransaction(), &gS.suid[kind], kRates[step].rate);
    if (sendMessage(message, n)) return;
    gS.streaming[kind] = step;
    if (kind == kAccel && wuji_sensors_stats[0] < 4) wuji_sensors_stats[0] = 4;
    static unsigned logged;
    if (!kKinds[kind].on_change && logged++ < 24)
        WUJI_LOG("wuji sensors: %s: an interval of %u us asked\n", kKinds[kind].type, kRates[step].interval);
}

static int kindOf(const WsnSuid *suid)
{
    for (unsigned k = 0; k < kSensors; ++k)
        if (gS.known[k] && gS.suid[k].low == suid->low && gS.suid[k].high == suid->high) return (int)k;
    return -1;
}

static void suidEvent(const WsnEvent *e)
{
    char type[24];
    WsnSuid suid;
    wuji_sensors_stats[6] = wuji_sensors_stats[6] + 1;
    if (wsn_parse_suid_event(e->payload, e->payload_length, type, sizeof type, &suid)) {
        if (wuji_sensors_stats[6] <= 12) WUJI_LOG("wuji sensors: SUID lookup for \"%s\" found no sensor\n", type);
        return;
    }
    for (unsigned k = 0; k < kSensors; ++k) {
        if (strcmp(type, kKinds[k].type)) continue;   /* register_updates repeats the answer */
        if (!gS.known[k]) {
            gS.suid[k] = suid;
            gS.known[k] = 1;
            if (k == kAccel && wuji_sensors_stats[0] < 3) wuji_sensors_stats[0] = 3;
            WUJI_LOG("wuji sensors: %s SUID %016llx%016llx\n", type, (unsigned long long)suid.high, (unsigned long long)suid.low);
        }
        enableSensor(k);
        return;
    }
}

#define WSN_ORIENT_TICKS (19200000ull * 9 / 100)

static void sinkSample(unsigned kind, const int32_t *v, uint64_t time)
{
    const WujiSensorsSampleSink sink = __atomic_load_n(&gS.sample_sink[kind], __ATOMIC_ACQUIRE);
    if (sink) sink(__atomic_load_n(&gS.sample_context[kind], __ATOMIC_ACQUIRE), v, time + gS.clock);
}

/* Both clocks count 19.2 MHz, so their difference is constant, and a message's arrival minus its sample time is that plus the delay. The
 * least one seen is kept; it creeps up by 0.1 % of the excess per sample in case the DSP's clock ever restarts. */
static void followClock(uint64_t timestamp)
{
    const uint64_t seen = mach_absolute_time() - timestamp;
    const int64_t excess = (int64_t)(seen - gS.clock);
    gS.clock = !gS.clock || excess < 0 || excess > 19200000ll ? seen : gS.clock + (uint64_t)(excess / 1000);
}

/* One sample of the sensor at DSP time t: passes on the value at the next point of the wanted grid, between the last sample and this one. A
 * sensor slower than the grid passes every sample as it is. */
static void passSample(unsigned kind, const int32_t *v, uint64_t t)
{
    const uint32_t asked = __atomic_load_n(&gS.interval[kind], __ATOMIC_ACQUIRE);
    const uint64_t interval = (asked ? asked : kind == kAccel ? 100000u : 0u) * 192ull / 10;
    const uint64_t last = gS.grid[kind].last;
    const unsigned count = kind == kFusion ? WUJI_FUSION_VALUES : 3;
    followClock(t);
    if (!interval) return;   /* nobody wants it any more; the request that stops it is on its way */
    if (t <= last || t - last >= interval || t - last > 19200000ull) {
        sinkSample(kind, v, t);
        gS.grid[kind].next = t + interval;
    } else if (t >= gS.grid[kind].next || gS.grid[kind].next - t > interval) {
        const uint64_t next = gS.grid[kind].next;
        int32_t w[WUJI_FUSION_VALUES];
        const uint64_t at = next > last && next <= t ? next : t;
        for (unsigned i = 0; i < count; ++i)
            w[i] = gS.grid[kind].v[i] + (int32_t)(((int64_t)v[i] - gS.grid[kind].v[i]) * (int64_t)(at - last) / (int64_t)(t - last));
        sinkSample(kind, w, at);
        gS.grid[kind].next = at + interval;
    }
    gS.grid[kind].last = t;
    for (unsigned i = 0; i < count; ++i) gS.grid[kind].v[i] = v[i];
}

/* sensor frame to display frame */
static void turn(const int32_t *raw, int32_t *v)
{
    for (unsigned i = 0; i < 3; ++i) v[i] = kAxisMap[i][1] < 0 ? -raw[(unsigned)kAxisMap[i][0]] : raw[(unsigned)kAxisMap[i][0]];
}

/* The gyroscope (rad/s, passed on in 1/1000 degree per second) and the magnetometer (uT, in nT). */
static void motionSample(unsigned kind, const WsnEvent *e)
{
    int32_t raw[3] = {0, 0, 0}, v[3];
    uint32_t status;
    if (wsn_parse_std_event(e->payload, e->payload_length, raw, 3, kind == kGyro ? 57296 : 1000, &status) < 3) {
        wuji_sensors_stats[2] = wuji_sensors_stats[2] + 1;
        return;
    }
    turn(raw, v);
    volatile int32_t *newest = wuji_sensors_motion[kind == kMag];
    newest[0] = v[0]; newest[1] = v[1]; newest[2] = v[2];
    newest[3] = newest[3] + 1;
    if (newest[3] == 1 || newest[3] == 100)
        WUJI_LOG("wuji sensors: %s sample %d: %d %d %d, status %u\n", kKinds[kind].type, newest[3], v[0], v[1], v[2], status);
    if (kind == kGyro && wsn_parse_std_event(e->payload, e->payload_length, raw, 3, 1 << 20, &status) == 3) turn(raw, gS.rate);
    passSample(kind, v, e->timestamp);
}

/* gravity: gravity, then the acceleration without it (m/s^2); gyro_cal: the bias (rad/s); game_rv: the quaternion x y z w. Each quaternion
 * goes out with the newest of the others. */
static void fusionSample(unsigned kind, const WsnEvent *e)
{
    int32_t raw[6] = {0, 0, 0, 0, 0, 0}, v[WUJI_FUSION_VALUES];
    uint32_t status;
    static unsigned seen[3];
    const int n = wsn_parse_std_event(e->payload, e->payload_length, raw, 6, kind == kGravity ? 106924 : kind == kGyroBias ? 1 << 20 : 1 << 30,
                                      &status);
    if (++seen[kind - kFusion] <= 2 || seen[kind - kFusion] == 200)
        WUJI_LOG("wuji sensors: %s sample %u: %d values %d %d %d %d %d %d, status %u\n", kKinds[kind].type, seen[kind - kFusion], n, raw[0],
                 raw[1], raw[2], raw[3], raw[4], raw[5], status);
    if (n < (kind == kGravity ? 6 : kind == kGyroBias ? 3 : 4)) {wuji_sensors_stats[2] = wuji_sensors_stats[2] + 1; return;}
    if (kind == kGravity) {turn(raw + 3, gS.linear); return;}
    if (kind == kGyroBias) {turn(raw, gS.bias); return;}
    const int32_t *last = gS.grid[kFusion].v;
    const int64_t dot = (int64_t)last[0] * raw[0] / 4 + (int64_t)last[1] * raw[1] / 4 + (int64_t)last[2] * raw[2] / 4 + (int64_t)last[3] * raw[3] / 4;
    for (unsigned i = 0; i < 4; ++i) v[i] = dot < 0 ? -raw[i] : raw[i];   /* q and -q are the same attitude; the next one to the last */
    for (unsigned i = 0; i < 3; ++i) {
        v[WUJI_FUSION_RATE + i] = gS.rate[i] - gS.bias[i];
        v[WUJI_FUSION_ACCELERATION + i] = gS.linear[i];
    }
    passSample(kFusion, v, e->timestamp);
}

static void hallSample(const WsnEvent *e)
{
    int32_t state = -1;
    static unsigned logged;
    const int bad = wsn_parse_state_event(e->payload, e->payload_length, &state);
    if (logged++ < 8) {
        const uint8_t *p = e->payload;
        const uint32_t n = e->payload_length;
        WUJI_LOG("wuji sensors: hall event %u, %u bytes %02x %02x %02x %02x %02x %02x %02x, state %d\n", e->msg_id, n, n > 0 ? p[0] : 0,
                 n > 1 ? p[1] : 0, n > 2 ? p[2] : 0, n > 3 ? p[3] : 0, n > 4 ? p[4] : 0, n > 5 ? p[5] : 0, n > 6 ? p[6] : 0, state);
    }
    if (bad) {wuji_sensors_stats[2] = wuji_sensors_stats[2] + 1; return;}
    wuji_sensors_cover = state == WSN_HALL_CLOSED;
}

static void accelSample(const WsnEvent *e)
{
    int32_t raw[3] = {0, 0, 0}, v[3];
    uint32_t status;
    if (wsn_parse_std_event(e->payload, e->payload_length, raw, 3, 1000, &status) < 3) {
        wuji_sensors_stats[2] = wuji_sensors_stats[2] + 1;
        return;
    }
    turn(raw, v);
    /* wuji-rot-test=<uptime s>: test only (off unless set). From then on the tablet "turns" every 4 s, landscape and portrait, 6 times;
     * WujiAdrenoUserClient.cpp logs when the picture follows. */
    static int32_t test = -1;
    if (test < 0) {
        static const char kArg[] __attribute__((section("__DATA_CONST,__const"))) = "wuji-rot-test";
        test = 0;
        (void)PE_parse_boot_argn(kArg, &test, sizeof test);
    }
    if (test > 0) {
        uint64_t ns;
        absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
        const int32_t step = ((int32_t)(ns / 1000000000ull) - test) / 4;
        if ((int32_t)(ns / 1000000000ull) >= test && step < 6) {v[0] = step & 1 ? 0 : 9800; v[1] = step & 1 ? 9800 : 0; v[2] = 0;}
    }
    wuji_sensors_accel[0] = v[0]; wuji_sensors_accel[1] = v[1]; wuji_sensors_accel[2] = v[2];
    wuji_sensors_accel[3] = wuji_sensors_accel[3] + 1;
    wuji_sensors_stats[7] = wuji_sensors_stats[7] + 1;
    wuji_sensors_stats[11] = (int32_t)status;
    if (wuji_sensors_stats[7] == 1)
        WUJI_LOG("wuji sensors: first accel sample %d %d %d mm/s^2 (raw %d %d %d) status %u\n", v[0], v[1], v[2], raw[0], raw[1], raw[2],
                 status);
    passSample(kAccel, v, e->timestamp);
    if (gS.oriented && e->timestamp - gS.oriented < WSN_ORIENT_TICKS) return;   /* the orientation needs 3 samples of 10 Hz */
    gS.oriented = e->timestamp;
    const uint8_t changed = wsn_orientation_update(&gS.orient, v[0], v[1], v[2]);
    if (!changed) return;
    wuji_sensors_orientation = changed;
    wuji_sensors_stats[9] = wuji_sensors_stats[9] + 1;
    WUJI_LOG("wuji sensors: orientation %u (accel %d %d %d)\n", changed, v[0], v[1], v[2]);
    const WujiSensorsSink sink = __atomic_load_n(&gS.sink, __ATOMIC_ACQUIRE);
    if (sink) sink(__atomic_load_n(&gS.sink_context, __ATOMIC_ACQUIRE), changed, v);
}

static void lightSample(const WsnEvent *e)
{
    int32_t lux[1] = {0};
    uint32_t status;
    if (wsn_parse_std_event(e->payload, e->payload_length, lux, 1, 1000, &status) < 1) {
        wuji_sensors_stats[2] = wuji_sensors_stats[2] + 1;
        return;
    }
    wuji_sensors_lux_milli = lux[0];
    if (++wuji_sensors_stats[8] == 1) WUJI_LOG("wuji sensors: first light sample %d milli-lux\n", lux[0]);
}

/* ---- the owner's side ---- */

/* The sink of orientation changes (the future HID device); may be set before or after the start. */
void wuji_sensors_set_sink(WujiSensorsSink sink, void *context)
{
    __atomic_store_n(&gS.sink, (WujiSensorsSink)0, __ATOMIC_RELEASE);   /* a replaced sink never sees the new context */
    __atomic_store_n(&gS.sink_context, context, __ATOMIC_RELEASE);
    __atomic_store_n(&gS.sink, sink, __ATOMIC_RELEASE);
}

/* The sink of every sample of one sensor. */
void wuji_sensors_set_sample_sink(unsigned sensor, WujiSensorsSampleSink sink, void *context)
{
    if (sensor >= kSensors) return;
    __atomic_store_n(&gS.sample_sink[sensor], (WujiSensorsSampleSink)0, __ATOMIC_RELEASE);
    __atomic_store_n(&gS.sample_context[sensor], context, __ATOMIC_RELEASE);
    __atomic_store_n(&gS.sample_sink[sensor], sink, __ATOMIC_RELEASE);
}

void wuji_sensors_set_interval(unsigned sensor, uint32_t microseconds)
{
    if (sensor >= kSensors || sensor == kGravity || kKinds[sensor].on_change) return;
    uint8_t step = 0;
    if (microseconds) for (step = 1; step < WSN_RATES - 1 && kRates[step].interval > microseconds; ++step) {}
    if (sensor == kMag && step > 4) step = 4;   /* qmc6308: 100 Hz at most */
    __atomic_store_n(&gS.interval[sensor], microseconds, __ATOMIC_RELEASE);
    __atomic_store_n(&gS.step[sensor], step, __ATOMIC_RELEASE);
}

/* The IPC router owner found service 0x190 (version 1) on the DSP's node and opened a port for it: send queues one QMI message to it
 * (0 queued) and must not block. Starts the lookups. Returns 0, or -1 when the feature is off. */
int wuji_sensors_attach(WujiSensorsSend send, void *context)
{
    if (!send) return -1;
    if (!__atomic_load_n(&gS.enabled, __ATOMIC_ACQUIRE)) {
        /* the router owner's thread may announce 0x190 before (or while) the late probe runs wuji_sensors_start: read the gate here too */
        uint32_t flags = 0;
        if (!PE_parse_boot_argn(kWujiF, &flags, sizeof flags) || !(flags & WUJI_F_SENSORS)) return -1;
        wuji_sensors_start();
        __atomic_store_n(&gS.enabled, (uint8_t)1, __ATOMIC_RELEASE);
    }
    gS.send_context = context;
    __atomic_store_n(&gS.send, send, __ATOMIC_RELEASE);
    gS.attached = 1;
    for (unsigned k = 0; k < kSensors; ++k) {gS.known[k] = 0; gS.streaming[k] = 0;}
    if (wuji_sensors_stats[0] < 2) wuji_sensors_stats[0] = 2;
    WUJI_LOG("wuji sensors: service 400 attached, looking up the sensors\n");
    uint8_t message[128];
    for (unsigned k = 0; k < kSensors; ++k)
        (void)sendMessage(message, wsn_build_suid_lookup(message, sizeof message, nextTransaction(), kKinds[k].type, 1));
    return 0;
}

/* Again for every wanted sensor not known yet: the DSP answers "no sensor" until its registry is loaded. Bounded by the caller. */
int wuji_sensors_retry(void)
{
    uint8_t message[128];
    int asked = 0;
    if (!gS.enabled || !gS.attached) return 0;
    for (unsigned k = 0; k < kSensors; ++k) {
        if (gS.known[k] && gS.streaming[k] == wantedStep(k)) continue;
        ++asked;
        if (gS.known[k]) enableSensor(k);
        else (void)sendMessage(message, wsn_build_suid_lookup(message, sizeof message, nextTransaction(), kKinds[k].type, 0));   /* any, not only the default one */
    }
    return asked;
}

/* The service went away (DSP restart, DEL_SERVER): forget the SUIDs; the next attach starts over. */
void wuji_sensors_detach(void)
{
    gS.attached = 0;
    __atomic_store_n(&gS.send, (WujiSensorsSend)0, __ATOMIC_RELEASE);
    if (gS.enabled) WUJI_LOG("wuji sensors: service 400 detached\n");
}

/* One QMI message from service 400 (a response or an indication), the whole message as the router delivered it. */
void wuji_sensors_receive(const uint8_t *data, uint32_t length)
{
    if (!gS.enabled || !gS.attached) return;
    wuji_sensors_stats[1] = wuji_sensors_stats[1] + 1;
    uint32_t result = 0, cursor = 0;
    uint64_t client = 0;
    const uint8_t *pb = 0;
    uint32_t pbLength = 0;
    const int kind = wsn_parse_qmi(data, length, &result, &client, &pb, &pbLength);
    if (kind == WSN_KIND_BAD) {wuji_sensors_stats[2] = wuji_sensors_stats[2] + 1; return;}
    if (kind == WSN_KIND_RESPONSE) {
        wuji_sensors_stats[10] = (int32_t)result;
        if (result) {
            if (++wuji_sensors_stats[5] <= 4) WUJI_LOG("wuji sensors: request refused, result 0x%x\n", result);
        }
        return;
    }
    if (kind != WSN_KIND_REPORT) return;
    WsnEvent e;
    int r = 0;
    for (unsigned k = 0; k < kSensors; ++k)   /* a client wants another rate */
        if (gS.known[k] && gS.streaming[k] != wantedStep(k)) enableSensor(k);
    for (unsigned guard = 0; guard < 64 && (r = wsn_next_event(pb, pbLength, &cursor, &e)) > 0; ++guard) {
        if (e.suid.low == WSN_SUID_LOOKUP_WORD && e.suid.high == WSN_SUID_LOOKUP_WORD) {
            if (e.msg_id == WSN_MSGID_SUID_EVENT) suidEvent(&e);
            continue;
        }
        const int k = kindOf(&e.suid);
        if (e.msg_id == WSN_MSGID_STD_SENSOR_EVENT && k == kAccel) accelSample(&e);
        else if (e.msg_id == WSN_MSGID_STD_SENSOR_EVENT && k == kLight) lightSample(&e);
        else if (e.msg_id == WSN_MSGID_STD_SENSOR_EVENT && (k == kGyro || k == kMag)) motionSample((unsigned)k, &e);
        else if (e.msg_id != WSN_MSGID_PHYSICAL_CONFIG_EVENT && k == kHall) hallSample(&e);
        else if (e.msg_id == WSN_MSGID_STD_SENSOR_EVENT && k >= kFusion) fusionSample((unsigned)k, &e);
        else {
            if (e.msg_id != WSN_MSGID_PHYSICAL_CONFIG_EVENT) wuji_sensors_stats[12] = wuji_sensors_stats[12] + 1;
            static unsigned logged;
            if (logged++ < 12) WUJI_LOG("wuji sensors: event %u of sensor %d, %u bytes\n", e.msg_id, k, e.payload_length);
        }
    }
    if (r < 0) wuji_sensors_stats[2] = wuji_sensors_stats[2] + 1;
}

/* From native_legacy_display_late_probe, after wuji_battery_start(): reads the gate only. Cheap, no thread, no register access. */
void wuji_sensors_start(void)
{
    uint32_t flags = 0;
    /* once: the first caller (the late probe or an early attach) decides; both may run, from different threads */
    if (__atomic_exchange_n(&gS.gate_read, (uint8_t)1, __ATOMIC_ACQ_REL)) return;
    if (!PE_parse_boot_argn(kWujiF, &flags, sizeof flags) || !(flags & WUJI_F_SENSORS)) return;
    __atomic_store_n(&gS.enabled, (uint8_t)1, __ATOMIC_RELEASE);
    if (wuji_sensors_stats[0] < 1) wuji_sensors_stats[0] = 1;
    WUJI_LOG("wuji sensors: on (wuji-f 0x%x); waiting for the ADSP's sensor service 400 (needs ADSP boot, IPCRTR, sensor_pd)\n", flags);
}
