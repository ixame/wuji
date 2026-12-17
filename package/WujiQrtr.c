/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The IPC router link to the audio DSP (GLINK channel "IPCRTR", which the DSP opens), the service locator on it, and the port of the
 * sensor client (WujiSensors.c, QMI service 400). After UniXNU-sheng's ShengQrtr.c: the same router and locator, on wuji's own ADSP
 * link, whose owner (WujiAudio.cpp) runs one thread, so packets wait in a queue here instead of behind sheng_adsp_send's lock.
 *
 * The domain list is Android's service registry on this device's platform: adspr.jsn root_pd, adsps.jsn sensor_pd, adspua.jsn
 * audio_pd, adspuo.jsn ois_pd. The instance number 74 is the one every Snapdragon's adsp*.jsn has (PD-mapper "instance_id"). */
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <IOKit/IOLib.h>
#include <pexpert/pexpert.h>
#include "WujiLog.h"
#include "QcomQrtr.h"
#include "WujiSensors.h"
#include "WujiQrtr.h"

#define WQ_CONST __attribute__((section("__DATA_CONST,__const")))
#define WUJI_F_SENSORS 0x40u
enum {kLocalNode = 1, kLocatorPort = 1, kSensorsPort = 2, kSensorsService = 0x190, kQueue = 32, kPacket = 512, kIntentSize = 4096,
      kIntentCount = 8};

static const char kWujiF[] WQ_CONST = "wuji-f";
static const char kChannel[] WQ_CONST = "IPCRTR";
static const char kAudioService[] WQ_CONST = "avs/audio";
static const char *const kAudio[] WQ_CONST = {kAudioService, NULL};
static const char kAudioPd[] WQ_CONST = "msm/adsp/audio_pd";
static const char kRootPd[] WQ_CONST = "msm/adsp/root_pd";
static const char kSensorPd[] WQ_CONST = "msm/adsp/sensor_pd";
static const char kOisPd[] WQ_CONST = "msm/adsp/ois_pd";
static const char kChargerPd[] WQ_CONST = "msm/adsp/charger_pd";
static const QcomPdDomain kDomains[] WQ_CONST = {
    {kAudioPd, 74, kAudio}, {kRootPd, 74, NULL}, {kSensorPd, 74, NULL}, {kOisPd, 74, NULL}, {kChargerPd, 74, NULL},
};

/* [0] stage (1 registered, 2 link up, 3 the DSP's hello, negative: failed), [1] packets in, [2] data in, [3] bad, [4] out, [5] refused,
 * [6] locator requests, [7] answers, [8] the DSP's node, [9] services announced, [10] link ups, [11] queue full */
volatile int32_t wuji_qrtr_stats[16];

static struct Router {
    QcomQrtr q;
    QcomGlink *glink;
    QcomGlinkChannel *channel;
    uint32_t head, count, logged;
    int attached;
    uint32_t sensor_node, sensor_port;
    struct {uint32_t length; uint8_t data[kPacket];} queue[kQueue];
    uint8_t storage[kIntentSize * kIntentCount];
} *gR;

static int queuePacket(void *context, const uint8_t *packet, uint32_t length)
{
    (void)context;
    if (length > kPacket || gR->count == kQueue) {wuji_qrtr_stats[11] = wuji_qrtr_stats[11] + 1; return -1;}
    const uint32_t at = (gR->head + gR->count++) % kQueue;
    memcpy(gR->queue[at].data, packet, length);
    gR->queue[at].length = length;
    return 0;
}

static int sensorsSend(void *context, const uint8_t *message, uint32_t length)
{
    (void)context;
    return qcom_qrtr_send_data(&gR->q, kSensorsPort, gR->sensor_node, gR->sensor_port, message, length);
}

static void sensorsReceive(void *context, QcomQrtr *q, uint32_t port, uint32_t node, uint32_t from, const uint8_t *data, uint32_t length)
{
    (void)context; (void)q; (void)port; (void)node; (void)from;
    wuji_sensors_receive(data, length);
}

static void locator(void *context, QcomQrtr *q, uint32_t port, uint32_t node, uint32_t from, const uint8_t *data, uint32_t length)
{
    (void)context;
    uint8_t answer[480];
    QcomQmiMessage m;
    uint32_t size = 0;
    char name[65] = {0};
    wuji_qrtr_stats[6] = wuji_qrtr_stats[6] + 1;
    if (!qcom_qmi_parse(data, length, &m)) {
        const uint8_t *text = qcom_qmi_tlv(&m, 0x01, &size);
        for (uint32_t i = 0; text && i < size && i < sizeof name - 1 && text[i] >= ' ' && text[i] < 127; ++i) name[i] = (char)text[i];
    }
    const uint32_t n = qcom_servloc_answer(kDomains, sizeof kDomains / sizeof kDomains[0], data, length, answer, sizeof answer);
    const int sent = n && !qcom_qrtr_send_data(q, port, node, from, answer, n);
    if (sent) wuji_qrtr_stats[7] = wuji_qrtr_stats[7] + 1;
    WUJI_LOG("wuji qrtr: the DSP asks where \"%s\" is: %u bytes, answered %d\n", name, n, sent);
}

static void linkState(void *context, QcomGlinkChannel *channel, int up)
{
    (void)context; (void)channel;
    WUJI_LOG("wuji qrtr: IPCRTR link %d\n", up);
    gR->head = gR->count = 0;
    gR->logged = 0;
    if (gR->attached) {wuji_sensors_detach(); gR->attached = 0;}
    gR->q.hello_sent = gR->q.hello_received = 0;
    gR->q.remote_count = 0;
    gR->q.remote_node = QCOM_QRTR_NODE_BROADCAST;
    wuji_qrtr_stats[0] = up ? 2 : 1;
    if (!up) return;
    wuji_qrtr_stats[10] = wuji_qrtr_stats[10] + 1;
    qcom_qrtr_start(&gR->q);
}

static void linkReceive(void *context, QcomGlinkChannel *channel, const uint8_t *data, uint32_t length)
{
    (void)context; (void)channel;
    qcom_qrtr_receive(&gR->q, data, length);
    if (gR->q.hello_received && wuji_qrtr_stats[0] == 2) {
        wuji_qrtr_stats[0] = 3;
        WUJI_LOG("wuji qrtr: hello from node %u\n", gR->q.remote_node);
    }
    /* New services, as they come: the list only grows until the link or a server goes. */
    if (gR->logged > gR->q.remote_count) gR->logged = gR->q.remote_count;
    for (; gR->logged < gR->q.remote_count; ++gR->logged)
        WUJI_LOG("wuji qrtr: service %u instance 0x%x at %u:%u\n", gR->q.remote[gR->logged].service, gR->q.remote[gR->logged].instance,
                 gR->q.remote[gR->logged].node, gR->q.remote[gR->logged].port);
    const int i = qcom_qrtr_find_remote(&gR->q, kSensorsService);
    if (i >= 0 && !gR->attached) {
        gR->sensor_node = gR->q.remote[i].node;
        gR->sensor_port = gR->q.remote[i].port;
        gR->attached = !wuji_sensors_attach(sensorsSend, NULL);
    } else if (i < 0 && gR->attached) {
        wuji_sensors_detach();
        gR->attached = 0;
    }
}

void wuji_qrtr_service(void)
{
    if (!gR) return;
    while (gR->count && gR->channel->up) {
        if (qcom_glink_send(gR->glink, gR->channel, gR->queue[gR->head].data, gR->queue[gR->head].length) == QcomGlinkAgain) break;
        gR->head = (gR->head + 1) % kQueue;
        gR->count--;
    }
    wuji_qrtr_stats[1] = (int32_t)gR->q.rx_packets; wuji_qrtr_stats[2] = (int32_t)gR->q.rx_data;
    wuji_qrtr_stats[3] = (int32_t)gR->q.rx_bad; wuji_qrtr_stats[4] = (int32_t)gR->q.tx_packets;
    wuji_qrtr_stats[5] = (int32_t)gR->q.tx_refused; wuji_qrtr_stats[9] = (int32_t)gR->q.remote_count;
    wuji_qrtr_stats[8] = gR->q.hello_received ? (int32_t)gR->q.remote_node : -1;
}

void wuji_qrtr_register(QcomGlink *glink)
{
    uint32_t flags = 0;
    if (gR || !PE_parse_boot_argn(kWujiF, &flags, sizeof flags) || !(flags & WUJI_F_SENSORS)) return;
    gR = (struct Router *)IOMallocZero(sizeof *gR);   /* the kernel's __DATA has no room for it */
    if (!gR) {wuji_qrtr_stats[0] = -1; return;}
    gR->glink = glink;
    qcom_qrtr_init(&gR->q, kLocalNode, queuePacket, NULL);
    qcom_qrtr_add_service(&gR->q, QCOM_SERVLOC_SERVICE, QCOM_SERVLOC_INSTANCE, kLocatorPort, locator, NULL);
    qcom_qrtr_add_service(&gR->q, 0, 0, kSensorsPort, sensorsReceive, NULL);
    const QcomGlinkClient client = {linkState, linkReceive};
    gR->channel = qcom_glink_channel(glink, kChannel, kIntentSize, kIntentCount, gR->storage, &client, NULL, 0);
    wuji_qrtr_stats[0] = gR->channel ? 1 : -2;
    WUJI_LOG("wuji qrtr: IPCRTR registered: %d\n", wuji_qrtr_stats[0]);
}
