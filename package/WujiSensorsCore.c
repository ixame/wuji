/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The Qualcomm SEE sensor client's wire format (WujiSensorsCore.h). Protobuf field numbers are sns_client.proto, sns_std.proto,
 * sns_suid.proto and sns_std_sensor.proto as Qualcomm's sensors HAL and postmarketOS' libssc use them; the QMI header and TLV layout as
 * UniXNU-sheng package/QcomQrtr.c:140-161 parses them. Pure C: no allocation, no floating point, every read bounded by its length. */
#include "WujiSensorsCore.h"

static uint16_t le16(const uint8_t *p) {return (uint16_t)(p[0] | p[1] << 8);}
static uint32_t le32(const uint8_t *p) {return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;}
static uint64_t le64(const uint8_t *p) {return (uint64_t)le32(p) | (uint64_t)le32(p + 4) << 32;}

/* ---- protobuf writer: a bounded cursor; any overflow poisons it (at > cap) ---- */
typedef struct {uint8_t *p; uint32_t at, cap;} Pb;

static void put8(Pb *b, uint8_t v) {if (b->at < b->cap) b->p[b->at] = v; b->at++;}
static void putVarint(Pb *b, uint64_t v) {
    do {uint8_t c = (uint8_t)(v & 0x7f); v >>= 7; put8(b, (uint8_t)(c | (v ? 0x80 : 0)));} while (v);
}
static void putTag(Pb *b, uint32_t field, uint32_t wire) {putVarint(b, (uint64_t)field << 3 | wire);}
static void putFixed32(Pb *b, uint32_t field, uint32_t v) {
    putTag(b, field, 5);
    for (unsigned i = 0; i < 4; ++i) put8(b, (uint8_t)(v >> (8 * i)));
}
static void putFixed64(Pb *b, uint32_t field, uint64_t v) {
    putTag(b, field, 1);
    for (unsigned i = 0; i < 8; ++i) put8(b, (uint8_t)(v >> (8 * i)));
}
static void putBytes(Pb *b, uint32_t field, const uint8_t *data, uint32_t length) {
    putTag(b, field, 2);
    putVarint(b, length);
    for (uint32_t i = 0; i < length; ++i) put8(b, data[i]);
}
/* A nested message whose length is known only after writing it: reserve one length byte (every nested message here is < 128 bytes),
 * then patch it; a longer one poisons the writer. */
static uint32_t openNested(Pb *b, uint32_t field) {putTag(b, field, 2); uint32_t at = b->at; put8(b, 0); return at;}
static void closeNested(Pb *b, uint32_t at) {
    uint32_t n = b->at - at - 1;
    if (n > 127) {b->at = b->cap + 1; return;}
    if (at < b->cap) b->p[at] = (uint8_t)n;
}

/* sns_std_suid {fixed64 suid_low = 1; fixed64 suid_high = 2;} */
static void putSuid(Pb *b, uint32_t field, const WsnSuid *suid) {
    uint32_t at = openNested(b, field);
    putFixed64(b, 1, suid->low);
    putFixed64(b, 2, suid->high);
    closeNested(b, at);
}

uint32_t wsn_build_request(uint8_t *out, uint32_t capacity, uint16_t transaction, const WsnSuid *suid, uint32_t msg_id,
                           const uint8_t *payload, uint32_t payload_length)
{
    /* QMI header (7) + TLV 0x01 header (3) + its u16 element count (2) + protobuf + TLV 0x10 use_jumbo_report (4) */
    if (!out || !suid || capacity < WSN_QMI_HEADER + 5 + 4 || payload_length > 127) return 0;
    const uint32_t pbAt = WSN_QMI_HEADER + 5;
    Pb b = {out + pbAt, 0, capacity - pbAt - 4};
    if (b.cap > WSN_QMI_MAX_PAYLOAD) b.cap = WSN_QMI_MAX_PAYLOAD;
    /* sns_client_request_msg {sns_std_suid suid = 1; fixed32 msg_id = 2; suspend_config susp_config = 3; sns_std_request request = 4;} */
    putSuid(&b, 1, suid);
    putFixed32(&b, 2, msg_id);
    uint32_t at = openNested(&b, 3);
    putTag(&b, 1, 0); putVarint(&b, 1);   /* client_proc_type = SNS_STD_CLIENT_PROCESSOR_APSS */
    putTag(&b, 2, 0); putVarint(&b, 0);   /* delivery_type = SNS_CLIENT_DELIVERY_WAKEUP */
    closeNested(&b, at);
    at = openNested(&b, 4);               /* sns_std_request {optional bytes payload = 2;} */
    if (payload_length) putBytes(&b, 2, payload, payload_length);
    closeNested(&b, at);
    if (b.at > b.cap) return 0;
    const uint32_t tlvs = 5 + b.at + 4;
    out[0] = 0;                           /* request */
    out[1] = (uint8_t)transaction; out[2] = (uint8_t)(transaction >> 8);
    out[3] = (uint8_t)WSN_QMI_REQ; out[4] = 0;
    out[5] = (uint8_t)tlvs; out[6] = (uint8_t)(tlvs >> 8);
    uint8_t *t = out + WSN_QMI_HEADER;
    t[0] = 0x01;                          /* payload: uint8 payload<SNS_CLIENT_REQ_LEN_MAX_V01>, u16 count first */
    t[1] = (uint8_t)(b.at + 2); t[2] = (uint8_t)((b.at + 2) >> 8);
    t[3] = (uint8_t)b.at; t[4] = (uint8_t)(b.at >> 8);
    t = out + pbAt + b.at;
    t[0] = 0x10; t[1] = 1; t[2] = 0; t[3] = 1;   /* use_jumbo_report = true */
    return WSN_QMI_HEADER + tlvs;
}

uint32_t wsn_build_suid_lookup(uint8_t *out, uint32_t capacity, uint16_t transaction, const char *data_type, int default_only)
{
    uint8_t payload[64];
    Pb b = {payload, 0, sizeof payload};
    uint32_t n = 0;
    while (data_type && data_type[n] && n < 48) ++n;
    if (!n || data_type[n]) return 0;
    /* sns_suid_req {string data_type = 1; bool register_updates = 2; bool default_only = 3;} */
    putBytes(&b, 1, (const uint8_t *)data_type, n);
    putTag(&b, 2, 0); putVarint(&b, 1);
    putTag(&b, 3, 0); putVarint(&b, default_only ? 1 : 0);
    if (b.at > b.cap) return 0;
    static const WsnSuid lookup __attribute__((section("__DATA_CONST,__const"))) = {WSN_SUID_LOOKUP_WORD, WSN_SUID_LOOKUP_WORD};   /* not __TEXT */
    return wsn_build_request(out, capacity, transaction, &lookup, WSN_MSGID_SUID_REQ, payload, b.at);
}

uint32_t wsn_build_stream(uint8_t *out, uint32_t capacity, uint16_t transaction, const WsnSuid *suid, uint32_t sample_rate_bits)
{
    uint8_t payload[8];
    Pb b = {payload, 0, sizeof payload};
    putFixed32(&b, 1, sample_rate_bits);  /* sns_std_sensor_config {float sample_rate = 1;} */
    if (b.at > b.cap) return 0;
    return wsn_build_request(out, capacity, transaction, suid, WSN_MSGID_STD_SENSOR_CONFIG, payload, b.at);
}

uint32_t wsn_build_on_change(uint8_t *out, uint32_t capacity, uint16_t transaction, const WsnSuid *suid)
{
    return wsn_build_request(out, capacity, transaction, suid, WSN_MSGID_ON_CHANGE_CONFIG, 0, 0);
}

uint32_t wsn_build_disable(uint8_t *out, uint32_t capacity, uint16_t transaction, const WsnSuid *suid)
{
    return wsn_build_request(out, capacity, transaction, suid, WSN_MSGID_CLIENT_DISABLE, 0, 0);
}

/* ---- QMI ---- */
static const uint8_t *tlv(const uint8_t *tlvs, uint32_t length, uint8_t type, uint32_t *size)
{
    for (uint32_t at = 0; at + 3 <= length;) {   /* UniXNU-sheng QcomQrtr.c:152-161 (qcom_qmi_tlv) */
        const uint32_t n = le16(tlvs + at + 1);
        if (n > length - at - 3) return 0;
        if (tlvs[at] == type) {*size = n; return tlvs + at + 3;}
        at += 3 + n;
    }
    return 0;
}

int wsn_parse_qmi(const uint8_t *data, uint32_t length, uint32_t *result, uint64_t *client_id, const uint8_t **pb, uint32_t *pb_length)
{
    if (!data || length < WSN_QMI_HEADER) return WSN_KIND_BAD;
    const uint8_t type = data[0];
    const uint16_t message = le16(data + 3);
    const uint32_t n = le16(data + 5);
    if (n > length - WSN_QMI_HEADER) return WSN_KIND_BAD;   /* UniXNU-sheng QcomQrtr.c:140-150 (qcom_qmi_parse) */
    const uint8_t *tlvs = data + WSN_QMI_HEADER;
    uint32_t size = 0;
    const uint8_t *v;
    if (type == 2 && message == WSN_QMI_REQ) {
        if (result) *result = (v = tlv(tlvs, n, 0x02, &size)) && size >= 4 ? (uint32_t)le16(v) << 16 | le16(v + 2) : 0xffffffffu;
        if (client_id) *client_id = (v = tlv(tlvs, n, 0x10, &size)) && size >= 8 ? le64(v) : 0;
        return WSN_KIND_RESPONSE;
    }
    if (type == 4 && (message == WSN_QMI_REPORT_IND || message == WSN_QMI_JUMBO_REPORT_IND)) {
        if (client_id) *client_id = (v = tlv(tlvs, n, 0x01, &size)) && size >= 8 ? le64(v) : 0;
        v = tlv(tlvs, n, 0x02, &size);
        if (!v || size < 2) return WSN_KIND_BAD;
        const uint32_t count = le16(v);
        if (count > size - 2) return WSN_KIND_BAD;
        *pb = v + 2;
        *pb_length = count;
        return WSN_KIND_REPORT;
    }
    return WSN_KIND_OTHER;
}

/* ---- protobuf reader ---- */
typedef struct {uint32_t field, wire; uint64_t value; const uint8_t *data; uint32_t length;} PbField;

static int readVarint(const uint8_t *p, uint32_t length, uint32_t *at, uint64_t *v)
{
    uint64_t r = 0;
    for (unsigned shift = 0; shift < 64; shift += 7) {
        if (*at >= length) return -1;
        const uint8_t c = p[(*at)++];
        r |= (uint64_t)(c & 0x7f) << shift;
        if (!(c & 0x80)) {*v = r; return 0;}
    }
    return -1;
}

/* 1 a field, 0 the end, -1 a bad message (groups, truncation) */
static int nextField(const uint8_t *p, uint32_t length, uint32_t *at, PbField *f)
{
    if (*at >= length) return 0;
    uint64_t key;
    if (readVarint(p, length, at, &key) || key >> 35) return -1;
    f->field = (uint32_t)(key >> 3);
    f->wire = (uint32_t)(key & 7);
    f->data = 0; f->length = 0; f->value = 0;
    /* if-chain, not a switch: a switch's jump table lands in __TEXT,__const, and the kernel's __TEXT is full */
    if (f->wire == 0) return readVarint(p, length, at, &f->value) ? -1 : 1;
    if (f->wire == 1) {if (length - *at < 8) return -1; f->value = le64(p + *at); f->data = p + *at; f->length = 8; *at += 8; return 1;}
    if (f->wire == 5) {if (length - *at < 4) return -1; f->value = le32(p + *at); f->data = p + *at; f->length = 4; *at += 4; return 1;}
    if (f->wire == 2) {
        uint64_t n;
        if (readVarint(p, length, at, &n) || n > length - *at) return -1;
        f->data = p + *at; f->length = (uint32_t)n; *at += (uint32_t)n;
        return 1;
    }
    return -1;
}

static int parseSuid(const uint8_t *p, uint32_t length, WsnSuid *suid)
{
    PbField f;
    uint32_t at = 0;
    int r, seen = 0;
    suid->low = suid->high = 0;
    while ((r = nextField(p, length, &at, &f)) > 0) {
        if (f.wire != 1) continue;
        if (f.field == 1) {suid->low = f.value; seen |= 1;}
        else if (f.field == 2) {suid->high = f.value; seen |= 2;}
    }
    return r < 0 || seen != 3 ? -1 : 0;
}

int wsn_next_event(const uint8_t *pb, uint32_t length, uint32_t *cursor, WsnEvent *event)
{
    /* sns_client_event_msg {sns_std_suid suid = 1; repeated sns_client_event events = 2;}: the SUID comes first on the wire, but is
     * looked up from the start every time so the walk does not depend on the order. */
    PbField f;
    uint32_t at = 0;
    int r;
    event->suid.low = event->suid.high = 0;
    while ((r = nextField(pb, length, &at, &f)) > 0)
        if (f.field == 1 && f.wire == 2) {if (parseSuid(f.data, f.length, &event->suid)) return -1; break;}
    if (r < 0) return -1;
    while ((r = nextField(pb, length, cursor, &f)) > 0) {
        if (f.field != 2 || f.wire != 2) continue;
        /* sns_client_event {fixed32 msg_id = 1; fixed64 timestamp = 2; bytes payload = 3;} */
        PbField e;
        uint32_t eat = 0;
        int er, seen = 0;
        event->payload = 0; event->payload_length = 0; event->timestamp = 0; event->msg_id = 0;
        while ((er = nextField(f.data, f.length, &eat, &e)) > 0) {
            if (e.field == 1 && e.wire == 5) {event->msg_id = (uint32_t)e.value; seen |= 1;}
            else if (e.field == 2 && e.wire == 1) event->timestamp = e.value;
            else if (e.field == 3 && e.wire == 2) {event->payload = e.data; event->payload_length = e.length;}
        }
        if (er < 0 || !(seen & 1)) return -1;
        return 1;
    }
    return r < 0 ? -1 : 0;
}

int wsn_parse_suid_event(const uint8_t *payload, uint32_t length, char *type, uint32_t type_capacity, WsnSuid *first)
{
    /* sns_suid_event {string data_type = 1; repeated sns_std_suid suid = 2;} */
    PbField f;
    uint32_t at = 0;
    int r, found = 0;
    if (type_capacity) type[0] = 0;
    while ((r = nextField(payload, length, &at, &f)) > 0) {
        if (f.field == 1 && f.wire == 2 && type_capacity) {
            uint32_t n = f.length < type_capacity - 1 ? f.length : type_capacity - 1;
            for (uint32_t i = 0; i < n; ++i) type[i] = (char)f.data[i];
            type[n] = 0;
        } else if (f.field == 2 && f.wire == 2 && !found) {
            if (parseSuid(f.data, f.length, first)) return -1;
            found = 1;
        }
    }
    return r < 0 || !found ? -1 : 0;
}

int wsn_parse_std_event(const uint8_t *payload, uint32_t length, int32_t *values, unsigned max_values, int32_t scale, uint32_t *status)
{
    /* sns_std_sensor_event {repeated float data = 1; sns_std_sensor_sample_status status = 2;}: data unpacked (proto2) or packed */
    PbField f;
    uint32_t at = 0;
    int r;
    unsigned count = 0;
    if (status) *status = 0;
    while ((r = nextField(payload, length, &at, &f)) > 0) {
        if (f.field == 1 && f.wire == 5) {
            if (count < max_values) values[count] = wsn_f32_scaled((uint32_t)f.value, scale);
            ++count;
        } else if (f.field == 1 && f.wire == 2) {
            if (f.length & 3) return -1;
            for (uint32_t i = 0; i < f.length; i += 4, ++count)
                if (count < max_values) values[count] = wsn_f32_scaled(le32(f.data + i), scale);
        } else if (f.field == 2 && f.wire == 0 && status) {
            *status = (uint32_t)f.value;
        }
    }
    if (r < 0) return -1;
    return (int)(count < max_values ? count : max_values);
}

int wsn_parse_state_event(const uint8_t *payload, uint32_t length, int32_t *state)
{
    PbField f;
    uint32_t at = 0;
    while (nextField(payload, length, &at, &f) > 0) {
        if (f.field != 1) continue;
        if (f.wire == 0 && f.value < 256) {*state = (int32_t)f.value; return 0;}
        if (f.wire == 5) {*state = wsn_f32_scaled((uint32_t)f.value, 1); return 0;}
        if (f.wire == 2 && f.length >= 4) {*state = wsn_f32_scaled(le32(f.data), 1); return 0;}
        return -1;
    }
    return -1;
}

uint32_t wsn_f32_bits(int32_t value, int shift)
{
    if (!value) return 0;
    const uint32_t m = value < 0 ? 0u - (uint32_t)value : (uint32_t)value;
    const int top = 31 - __builtin_clz(m);
    const uint32_t mantissa = top > 23 ? m >> (top - 23) : m << (23 - top);
    return (value < 0 ? 0x80000000u : 0) | (uint32_t)(top - shift + 127) << 23 | (mantissa & 0x7fffff);
}

int32_t wsn_f32_scaled(uint32_t bits, int32_t scale)
{
    const int negative = (bits >> 31) ^ (scale < 0);
    const uint32_t exponent = (bits >> 23) & 0xff;
    uint64_t mantissa = bits & 0x7fffff;
    const uint64_t s = scale < 0 ? (uint64_t)(-(int64_t)scale) : (uint64_t)scale;
    if (exponent == 0xff) return mantissa ? 0 : (negative ? -INT32_MAX : INT32_MAX);
    if (exponent) mantissa |= 0x800000; else if (!mantissa) return 0;
    /* value = mantissa * 2^(e - 150), e = max(exponent, 1); mantissa < 2^24 and s <= 2^31, so the product fits 55 bits */
    const int shift = (int)(exponent ? exponent : 1) - 150;
    uint64_t m = mantissa * s;
    uint64_t magnitude;
    if (shift >= 0) {
        if (shift > 8 || m > (0x7fffffffull >> shift)) magnitude = 0x80000000ull;
        else magnitude = m << shift;
    } else if (shift < -62) {
        magnitude = 0;
    } else {
        magnitude = (m + (1ull << (-shift - 1))) >> -shift;   /* round half up */
    }
    if (negative) return magnitude >= 0x7fffffffull ? -INT32_MAX : -(int32_t)magnitude;   /* symmetric: callers may negate */
    return magnitude >= 0x80000000ull ? INT32_MAX : (int32_t)magnitude;
}

/* ---- orientation ---- */
uint8_t wsn_orientation_update(WsnOrientState *state, int32_t x, int32_t y, int32_t z)
{
    enum {kG = 9807, kLimit = kG * 14 / 10};
    /* Any axis above 1.4 g already fails the magnitude test; rejecting it first keeps the squares small: three saturated samples
     * (+-INT32_MAX from an Inf) would overflow int64, and the kernel is built with -fsanitize=signed-integer-overflow. */
    if (x > kLimit || x < -kLimit || y > kLimit || y < -kLimit || z > kLimit || z < -kLimit) {state->count = 0; return 0;}
    const int64_t xx = (int64_t)x * x, yy = (int64_t)y * y, zz = (int64_t)z * z, m2 = xx + yy + zz;
    /* between 0.6 g and 1.4 g: otherwise the tablet is being moved and gravity is not what dominates */
    if (m2 < (int64_t)(kG * 6 / 10) * (kG * 6 / 10) || m2 > (int64_t)kLimit * kLimit) {state->count = 0; return 0;}
    uint8_t candidate;
    if (zz * 4 > m2 * 3) {
        candidate = z > 0 ? WSN_ORIENT_FACE_UP : WSN_ORIENT_FACE_DOWN;   /* within 30 degrees of flat */
    } else if (xx * 16 > yy * 25) {
        candidate = x > 0 ? WSN_ORIENT_LANDSCAPE_LEFT : WSN_ORIENT_LANDSCAPE_RIGHT;   /* right edge up: home side right */
    } else if (yy * 16 > xx * 25) {
        candidate = y > 0 ? WSN_ORIENT_PORTRAIT : WSN_ORIENT_PORTRAIT_UPSIDE_DOWN;
    } else {
        state->count = 0;   /* near a diagonal: keep what is shown (hysteresis) */
        return 0;
    }
    if (candidate == state->current) {state->count = 0; return 0;}
    if (candidate != state->candidate) {state->candidate = candidate; state->count = 1; return 0;}
    if (++state->count < 3) return 0;
    state->current = candidate;
    state->count = 0;
    return candidate;
}
