/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The Qualcomm sensor client (SEE, "Sensors Execution Environment") as the wuji tablet's ADSP serves it, without any kernel dependency
 * (host-testable): QMI service 400 (0x190, wuji.dts remoteproc-adsp glink-edge qcom,adsp_qrtr "qcom,no-wake-svc = <0x190>"), whose one
 * request (SNS_CLIENT_REQ 0x20) and two indications (SNS_CLIENT_REPORT_IND 0x21, SNS_CLIENT_JUMBO_REPORT_IND 0x22) carry protobuf
 * messages of sns_client.proto / sns_std.proto / sns_suid.proto / sns_std_sensor.proto (the public message definitions used by
 * Qualcomm's sensors HAL and by postmarketOS' libssc). Only the wire format is here: building a request, walking an indication's
 * events, the SUID lookup answer, the standard sensor sample (floats turned into scaled integers without the FPU: the kernel is built
 * with -mgeneral-regs-only), and an integer orientation classifier for backboardd's orientation (UIDeviceOrientation numbering).
 * The QMI header layout and TLV walk are UniXNU-sheng's (package/QcomQrtr.c:140-161, qcom_qmi_parse/qcom_qmi_tlv), repeated here
 * because wuji has no QcomQrtr.c yet. Nothing here allocates or waits. */
#ifndef WUJI_SENSORS_CORE_H
#define WUJI_SENSORS_CORE_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define WSN_QMI_SERVICE 0x190u            /* SNS_CLIENT_SVC_ID_V01 */
#define WSN_QMI_REQ 0x20u                 /* SNS_CLIENT_REQ_V01 (and its response) */
#define WSN_QMI_REPORT_IND 0x21u          /* SNS_CLIENT_REPORT_IND_V01 */
#define WSN_QMI_JUMBO_REPORT_IND 0x22u    /* SNS_CLIENT_JUMBO_REPORT_IND_V01 */
#define WSN_QMI_HEADER 7u
#define WSN_QMI_MAX_PAYLOAD 1000u         /* SNS_CLIENT_REQ_LEN_MAX_V01 */

/* message ids inside the protobuf messages (sns_suid.proto, sns_std.proto, sns_std_sensor.proto) */
enum {
    WSN_MSGID_SUID_REQ = 512,             /* SNS_SUID_MSGID_SNS_SUID_REQ */
    WSN_MSGID_SUID_EVENT = 768,           /* SNS_SUID_MSGID_SNS_SUID_EVENT */
    WSN_MSGID_STD_SENSOR_CONFIG = 513,    /* SNS_STD_SENSOR_MSGID_SNS_STD_SENSOR_CONFIG: streaming sensors */
    WSN_MSGID_ON_CHANGE_CONFIG = 514,     /* SNS_STD_SENSOR_MSGID_SNS_STD_ON_CHANGE_CONFIG: ambient light */
    WSN_MSGID_PHYSICAL_CONFIG_EVENT = 768,/* SNS_STD_SENSOR_MSGID_SNS_STD_SENSOR_PHYSICAL_CONFIG_EVENT (a data sensor's 768) */
    WSN_MSGID_STD_SENSOR_EVENT = 1025,    /* SNS_STD_SENSOR_MSGID_SNS_STD_SENSOR_EVENT */
    WSN_MSGID_CLIENT_DISABLE = 10,        /* SNS_CLIENT_MSGID_SNS_CLIENT_DISABLE_REQ */
};

/* The SUID lookup sensor's fixed SUID (sns_suid.proto: 0xabababababababab twice). */
#define WSN_SUID_LOOKUP_WORD 0xababababababababull

typedef struct {uint64_t low, high;} WsnSuid;

/* One event of an indication (sns_client_event_msg.sns_client_event). payload points into the message. */
typedef struct {
    WsnSuid suid;          /* the sending sensor (sns_client_event_msg.suid) */
    uint32_t msg_id;
    uint64_t timestamp;    /* QTimer ticks (19.2 MHz) */
    const uint8_t *payload;
    uint32_t payload_length;
} WsnEvent;

/* ---- requests ---- */
/* A whole QMI SNS_CLIENT_REQ for sensor suid: msg_id with payload (may be empty), APSS client, wakeup delivery, jumbo reports allowed.
 * Returns the message length, 0 when it does not fit capacity. */
uint32_t wsn_build_request(uint8_t *out, uint32_t capacity, uint16_t transaction, const WsnSuid *suid, uint32_t msg_id,
                           const uint8_t *payload, uint32_t payload_length);
/* The SUID lookup for one data type ("accel", "gyro", "ambient_light", ...), default sensor only, with updates. */
uint32_t wsn_build_suid_lookup(uint8_t *out, uint32_t capacity, uint16_t transaction, const char *data_type, int default_only);
/* Streaming at sample_rate_bits (an IEEE-754 single, e.g. 0x41200000 = 10.0 Hz): sns_std_sensor_config. */
uint32_t wsn_build_stream(uint8_t *out, uint32_t capacity, uint16_t transaction, const WsnSuid *suid, uint32_t sample_rate_bits);
/* On-change sensors (ambient light): msg 514 with an empty payload. */
uint32_t wsn_build_on_change(uint8_t *out, uint32_t capacity, uint16_t transaction, const WsnSuid *suid);

/* Ends the streaming of sensor suid (sns_client's disable request). */
uint32_t wsn_build_disable(uint8_t *out, uint32_t capacity, uint16_t transaction, const WsnSuid *suid);

/* ---- received messages ---- */
enum {WSN_KIND_BAD = -1, WSN_KIND_OTHER = 0, WSN_KIND_RESPONSE = 1, WSN_KIND_REPORT = 2};
/* Classifies a whole QMI message of the service. RESPONSE: *result (QMI result<<16 | error) and *client_id. REPORT: the protobuf
 * sns_client_event_msg in *pb and *pb_length. */
int wsn_parse_qmi(const uint8_t *data, uint32_t length, uint32_t *result, uint64_t *client_id, const uint8_t **pb, uint32_t *pb_length);
/* Walks the events of a sns_client_event_msg: *cursor starts at 0; returns 1 with *event filled, 0 at the end, -1 on a bad message. */
int wsn_next_event(const uint8_t *pb, uint32_t length, uint32_t *cursor, WsnEvent *event);
/* sns_suid_event: copies the data type (zero-terminated, truncated to type_capacity) and the first SUID. 0 ok, -1 bad or no SUID. */
int wsn_parse_suid_event(const uint8_t *payload, uint32_t length, char *type, uint32_t type_capacity, WsnSuid *first);
/* sns_std_sensor_event: up to max_values floats, each scaled by scale and rounded (e.g. 1000: m/s^2 -> mm/s^2), and the status.
 * Returns the number of values, -1 on a bad message. */
int wsn_parse_std_event(const uint8_t *payload, uint32_t length, int32_t *values, unsigned max_values, int32_t scale, uint32_t *status);

/* The first field of an event that carries one state (the hall sensor's): an enumeration, or a float rounded to an integer. 0 ok, -1 not
 * such an event. */
int wsn_parse_state_event(const uint8_t *payload, uint32_t length, int32_t *state);

/* value / 2^shift as the bits of an IEEE-754 single (rounded towards zero). */
uint32_t wsn_f32_bits(int32_t value, int shift);

/* IEEE-754 single (bits) times scale, rounded to nearest and saturated to [-INT32_MAX, INT32_MAX] (so the result can always be negated),
 * integer arithmetic only. NaN gives 0. */
int32_t wsn_f32_scaled(uint32_t bits, int32_t scale);

/* ---- orientation ---- */
/* UIDeviceOrientation numbering, what BKSAccelerometer's delegate and SpringBoard use. */
enum {
    WSN_ORIENT_UNKNOWN = 0, WSN_ORIENT_PORTRAIT = 1, WSN_ORIENT_PORTRAIT_UPSIDE_DOWN = 2, WSN_ORIENT_LANDSCAPE_LEFT = 3,
    WSN_ORIENT_LANDSCAPE_RIGHT = 4, WSN_ORIENT_FACE_UP = 5, WSN_ORIENT_FACE_DOWN = 6,
};
typedef struct {
    uint8_t current, candidate, count, pad;
} WsnOrientState;
/* One accelerometer sample in mm/s^2 in the sensor's frame, already rotated into the display frame by the caller (x right, y up, z out
 * of the screen, Android's convention for the device frame). Returns the new orientation when it changed, 0 otherwise. A sample far from
 * 1 g (shaking) is ignored; a candidate must repeat 3 times in a row (0.3 s at 10 Hz) before it is reported. */
uint8_t wsn_orientation_update(WsnOrientState *state, int32_t x, int32_t y, int32_t z);

#ifdef __cplusplus
}
#endif
#endif
