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
 * looks up the default accelerometer and ambient light sensor, streams the accelerometer at 10 Hz, keeps the newest samples in
 * wuji_sensors_* for the boot log, derives the device orientation, and passes every change to a sink (wuji_sensors_set_sink) for the
 * HID device that will publish it. */
#include <stdint.h>
#include <string.h>
#include <pexpert/pexpert.h>
#include "WujiLog.h"
#include "WujiSensorsCore.h"
#include "WujiSensors.h"

#define WUJI_F_SENSORS 0x40u
static const char kWujiF[] __attribute__((section("__DATA_CONST,__const"))) = "wuji-f";

/* [0] stage (1 enabled, 2 attached, 3 accel SUID known, 4 accel streaming, negative: failure), [1] messages in, [2] bad messages,
 * [3] requests sent, [4] sends refused, [5] responses with an error, [6] SUID events, [7] accel samples, [8] light samples,
 * [9] orientation changes, [10] the last QMI result (result << 16 | error), [11] the last sample status, [12] unknown events */
volatile int32_t wuji_sensors_stats[16];
/* newest accelerometer sample in mm/s^2 in the display frame (x, y, z) and its count; newest light level in milli-lux */
volatile int32_t wuji_sensors_accel[4];
volatile int32_t wuji_sensors_lux_milli;
volatile uint32_t wuji_sensors_orientation;   /* WSN_ORIENT_* */


enum {kAccel, kLight, kGyro, kSensors};
typedef struct {
    char type[14];           /* the SEE data type, inline: no pointer (and so no fixup) in the constant table */
    uint8_t on_change;       /* 514 instead of a sample rate */
    uint8_t wanted;          /* looked up and enabled; the gyroscope stays off until a consumer exists (power) */
} SensorKind;
static const SensorKind kKinds[kSensors] __attribute__((section("__DATA_CONST,__const"))) = {
    {"accel", 0, 1}, {"ambient_light", 1, 1}, {"gyro", 0, 0},
};
/* The sensor frame -> display frame: rows of {source axis, sign}. Identity until the first hardware log (wuji_sensors_accel with the
 * tablet held portrait, home side down: y should read about +9807) shows the panel's rotation against the sensor. */
static const int8_t kAxisMap[3][2] __attribute__((section("__DATA_CONST,__const"))) = {{0, 1}, {1, 1}, {2, 1}};
#define WSN_RATE_10HZ 0x41200000u   /* 10.0f */

static struct {
    uint8_t gate_read, enabled, attached, known[kSensors], streaming[kSensors];
    uint16_t transaction;
    WsnSuid suid[kSensors];
    WsnOrientState orient;
    WujiSensorsSend send;
    void *send_context;
    WujiSensorsSink sink;
    void *sink_context;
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

static void enableSensor(unsigned kind)
{
    uint8_t message[128];
    uint32_t n = kKinds[kind].on_change ? wsn_build_on_change(message, sizeof message, nextTransaction(), &gS.suid[kind])
                                        : wsn_build_stream(message, sizeof message, nextTransaction(), &gS.suid[kind], WSN_RATE_10HZ);
    if (sendMessage(message, n)) return;   /* not streaming: the next SUID answer (register_updates) retries */
    gS.streaming[kind] = 1;
    if (kind == kAccel && wuji_sensors_stats[0] < 4) wuji_sensors_stats[0] = 4;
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
        WUJI_LOG("wuji sensors: SUID lookup for \"%s\" found no sensor\n", type);
        return;
    }
    for (unsigned k = 0; k < kSensors; ++k) {
        if (!kKinds[k].wanted || strcmp(type, kKinds[k].type)) continue;
        if (gS.known[k] && gS.streaming[k]) return;   /* register_updates repeats the answer */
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

static void accelSample(const WsnEvent *e)
{
    int32_t raw[3] = {0, 0, 0}, v[3];
    uint32_t status;
    if (wsn_parse_std_event(e->payload, e->payload_length, raw, 3, 1000, &status) < 3) {
        wuji_sensors_stats[2] = wuji_sensors_stats[2] + 1;
        return;
    }
    for (unsigned i = 0; i < 3; ++i) v[i] = kAxisMap[i][1] < 0 ? -raw[(unsigned)kAxisMap[i][0]] : raw[(unsigned)kAxisMap[i][0]];
    wuji_sensors_accel[0] = v[0]; wuji_sensors_accel[1] = v[1]; wuji_sensors_accel[2] = v[2];
    wuji_sensors_accel[3] = wuji_sensors_accel[3] + 1;
    wuji_sensors_stats[7] = wuji_sensors_stats[7] + 1;
    wuji_sensors_stats[11] = (int32_t)status;
    if (wuji_sensors_stats[7] == 1)
        WUJI_LOG("wuji sensors: first accel sample %d %d %d mm/s^2 (raw %d %d %d) status %u\n", v[0], v[1], v[2], raw[0], raw[1], raw[2],
                 status);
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
        if (kKinds[k].wanted) (void)sendMessage(message, wsn_build_suid_lookup(message, sizeof message, nextTransaction(), kKinds[k].type));
    return 0;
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
    for (unsigned guard = 0; guard < 64 && (r = wsn_next_event(pb, pbLength, &cursor, &e)) > 0; ++guard) {
        if (e.suid.low == WSN_SUID_LOOKUP_WORD && e.suid.high == WSN_SUID_LOOKUP_WORD) {
            if (e.msg_id == WSN_MSGID_SUID_EVENT) suidEvent(&e);
            continue;
        }
        const int k = kindOf(&e.suid);
        if (e.msg_id == WSN_MSGID_STD_SENSOR_EVENT && k == kAccel) accelSample(&e);
        else if (e.msg_id == WSN_MSGID_STD_SENSOR_EVENT && k == kLight) lightSample(&e);
        else if (e.msg_id != WSN_MSGID_PHYSICAL_CONFIG_EVENT) wuji_sensors_stats[12] = wuji_sensors_stats[12] + 1;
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
