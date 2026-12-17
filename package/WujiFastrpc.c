/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* FastRPC to the sensors domain of the audio DSP: GLINK channel "fastrpcglink-apps-dsp", which the DSP opens. What /vendor/bin/sscrpcd
 * does on Android, read from a trace of it on this tablet (tracepoints fastrpc_*):
 *   1. handle 1, scalars 0x00010000: attach to the static sensors domain (argument: the client id); domain 2 in the context's low bits
 *   2. handle 7, scalars 0x05000000: adsp_listener1 init2
 *   3. handle 8, scalars 0x02020200: remotectl1 open1 of the default listener -> its handle
 *   4. handle 7, scalars 0x06020200: next2, over and over: hands back the last call's result and waits for the DSP's next call
 *   5. the handle of 3, scalars 0x02000000: register; the DSP may keep this one until the domain ends
 * Wire format (facts of Linux drivers/misc/fastrpc.c and Qualcomm's BSD fastrpc): a message names a buffer holding, for n arguments,
 * {u64 address, length}[n], {u32 pages, first}[n], {u64 address, size}[n], 16 u64 descriptors, 64 u32 checksums, one u32, then each
 * argument aligned to 128. The stream index (compute-cb 5 for the sensors domain) is in bits 63:56 of every address the DSP gets.
 * Everything runs on WujiAudio.cpp's thread. The shared window is mapped as device memory: 32-bit accesses only. */
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <IOKit/IOLib.h>
#include <pexpert/pexpert.h>
#include <mach/mach_time.h>
#include <kern/clock.h>
#include "WujiLog.h"
#include "QcomGlink.h"
#include "WujiAudio.h"
#include "WujiFastrpc.h"
#include "WujiSensors.h"

#define FR_CONST __attribute__((section("__DATA_CONST,__const")))
#define WUJI_F_SENSORS 0x40u
enum {kSid = 5, kDomain = 2, kClient = 1, kIntentSize = 512, kIntentCount = 16, kPacked = 64 * 1024, kMaxArgs = 4};
enum {CallAttach, CallInit, CallOpen, CallRegister, CallNext, kCalls};
static const char kWujiF[] FR_CONST = "wuji-f";
static const char kChannel[] FR_CONST = "fastrpcglink-apps-dsp";
static const char kDir[] FR_CONST = "qcom/sensors";
static const char kFile[] FR_CONST = "registry.bin";
static const char kListener[] FR_CONST =
    "file:///libadsp_default_listener1_skel.so?adsp_default_listener1_skel_handle_invoke&_modver=1.0&_dom=adsp";
static const char kN0[] FR_CONST = "attach", kN1[] FR_CONST = "listener init", kN2[] FR_CONST = "open default listener",
    kN3[] FR_CONST = "register", kN4[] FR_CONST = "next";
static const char *const kNames[kCalls] FR_CONST = {kN0, kN1, kN2, kN3, kN4};

/* [0] stage (1 registered, 2 link up, 3 attached, 4 listener, 5 waiting for calls; negative: failed call), [1] messages out, [2] answers,
 * [3] last error, [4] unknown answers */
volatile int32_t wuji_fastrpc_stats[8];
extern volatile int32_t wuji_sensors_stats[16];
extern volatile int32_t native_adsp_stats[16];   /* WujiAudio.cpp: [2] doorbells */
extern volatile uint32_t wuji_adsp_doorbell_sig[3] __attribute__((weak_import));   /* WujiAudio.cpp: GLINK, SMP2P, other */

struct Message {uint32_t client, thread; uint64_t context; uint32_t handle, scalars; uint64_t address, size;};
_Static_assert(sizeof(struct Message) == 40, "fastrpc message");
struct Buffer {const void *in; void *out; uint32_t length;};
struct Call {uint32_t base, room, sequence; uint8_t busy, queued; struct Message message; uint32_t outAt[kMaxArgs];};

static struct Link {
    QcomGlink *glink;
    QcomGlinkChannel *channel;
    volatile uint8_t *va;
    uint64_t pa;
    WujiFrFiles *files;
    struct Call call[kCalls];
    uint32_t sequence, listener, attaches;
    uint64_t attachAt;   /* when to attach again, 0: not due */
    /* next2: the DSP's call and our answer, packed */
    uint32_t dspContext, answerLength;
    int32_t answer;
    uint32_t primIn[4];
    uint64_t in[kPacked / 8], out[kPacked / 8];
    uint8_t storage[kIntentSize * kIntentCount];
} *gL;
static WujiFrFiles *gFiles;

static void toDevice(uint32_t at, const void *data, uint32_t length)
{
    const uint8_t *p = (const uint8_t *)data;
    for (uint32_t i = 0; i < length; i += 4) {
        uint32_t w = 0;
        memcpy(&w, p + i, length - i < 4 ? length - i : 4);
        *(volatile uint32_t *)(gL->va + at + i) = w;
    }
}
static void fromDevice(void *data, uint32_t at, uint32_t length)
{
    uint8_t *p = (uint8_t *)data;
    for (uint32_t i = 0; i < length; i += 4) {
        const uint32_t w = *(volatile uint32_t *)(gL->va + at + i);
        memcpy(p + i, &w, length - i < 4 ? length - i : 4);
    }
}

static void push(void)
{
    for (unsigned k = 0; k < kCalls; ++k) {
        struct Call *c = &gL->call[k];
        if (!c->queued) continue;
        if (!gL->channel->up || qcom_glink_send(gL->glink, gL->channel, &c->message, sizeof c->message) != QcomGlinkOk) return;
        c->queued = 0;
        wuji_fastrpc_stats[1] = wuji_fastrpc_stats[1] + 1;
    }
}

/* b[0..ins) are inputs, b[ins..ins + outs) outputs. */
static void invoke(unsigned k, uint32_t handle, uint32_t scalars, const struct Buffer *b)
{
    struct Call *c = &gL->call[k];
    const uint32_t ins = scalars >> 16 & 0xff, n = ins + (scalars >> 8 & 0xff), meta = 40 * n + 16 * 8 + 64 * 4 + 4;
    uint8_t head[40 * kMaxArgs + 16 * 8 + 64 * 4 + 4];
    const uint64_t sid = (uint64_t)kSid << 56;
    if (c->busy || n > kMaxArgs) return;
    memset(head, 0, sizeof head);
    uint32_t at = (meta + 127) & ~127u;
    for (uint32_t i = 0; i < n; ++i) {
        const uint64_t length = b[i].length;
        memcpy(head + 16 * i + 8, &length, 8);
        const uint32_t list[2] = {length ? 1u : 0u, i};
        memcpy(head + 16 * n + 8 * i, list, 8);
        c->outAt[i] = 0;
        if (!length) continue;
        at = (at + 127) & ~127u;
        if (at > c->room || b[i].length > c->room - at) {
            wuji_fastrpc_stats[0] = -20;
            WUJI_LOG("wuji fastrpc: argument %u of scalars 0x%x does not fit\n", i, scalars);
            return;
        }
        const uint64_t pa = gL->pa + c->base + at;   /* the DSP takes the page from the list and the offset from the address */
        const uint64_t page[2] = {(pa & ~4095ull) | sid, ((pa + length + 4095) & ~4095ull) - (pa & ~4095ull)};
        memcpy(head + 16 * i, &pa, 8);
        memcpy(head + 24 * n + 16 * i, page, 16);
        if (i < ins) toDevice(c->base + at, b[i].in, b[i].length);
        c->outAt[i] = c->base + at;
        at += b[i].length;
    }
    toDevice(c->base, head, meta);
    __asm__ volatile("dsb sy" ::: "memory");
    c->sequence = ++gL->sequence;
    const struct Message m = {k == CallAttach ? 0 : kClient, k + 1, (uint64_t)c->sequence << 16 | (k + 1) << 8 | kDomain, handle, scalars,
                              (gL->pa + c->base) | sid, (at + 4095) & ~4095u};
    c->message = m;
    c->busy = c->queued = 1;
    push();
}

static void attach(void)
{
    const uint32_t client = kClient;
    const struct Buffer b[1] = {{&client, 0, 4}};
    gL->attachAt = 0;
    invoke(CallAttach, 1, 0x00010000, b);
}

static void next(void)
{
    gL->primIn[0] = gL->dspContext;
    gL->primIn[1] = (uint32_t)gL->answer;
    gL->primIn[2] = gL->answer ? 0 : gL->answerLength;
    gL->primIn[3] = kPacked;
    const struct Buffer b[4] = {{gL->primIn, 0, 16}, {gL->out, 0, gL->primIn[2]}, {0, 0, 16}, {0, 0, kPacked}};
    invoke(CallNext, 7, 0x06020200, b);
}

static void finished(unsigned k, int32_t result)
{
    struct Call *c = &gL->call[k];
    c->busy = 0;
    if (k == CallAttach && result && gL->attaches < 120) {   /* the sensors domain starts a little after the link (0x80000410 until then) */
        uint64_t step;
        if (!gL->attaches++) WUJI_LOG("wuji fastrpc: attach: 0x%x, asking again every 250 ms\n", (uint32_t)result);
        nanoseconds_to_absolutetime(250000000ull, &step);
        gL->attachAt = mach_absolute_time() + step;
        return;
    }
    if (k != CallNext || result) WUJI_LOG("wuji fastrpc: %s: 0x%x\n", kNames[k], (uint32_t)result);
    if (result) {
        wuji_fastrpc_stats[3] = result;
        if (k != CallRegister) wuji_fastrpc_stats[0] = -(int32_t)(k + 1);
        return;   /* the domain is gone or refuses: the rest of the system does not need it */
    }
    switch (k) {
    case CallAttach:
        wuji_fastrpc_stats[0] = 3;
        invoke(CallInit, 7, 0x05000000, 0);
        break;
    case CallInit: {
        wuji_fastrpc_stats[0] = 4;
        gL->dspContext = 0;
        gL->answer = -1;
        gL->answerLength = 0;
        next();
        const uint32_t prim[2] = {sizeof kListener, 255};
        char name[sizeof kListener];
        memcpy(name, kListener, sizeof name);
        const struct Buffer b[4] = {{prim, 0, 8}, {name, 0, sizeof name}, {0, 0, 8}, {0, 0, 255}};
        invoke(CallOpen, 8, 0x02020200, b);
        break;
    }
    case CallOpen: {
        uint32_t r[2];
        fromDevice(r, c->outAt[2], 8);
        WUJI_LOG("wuji fastrpc: default listener handle 0x%x, error 0x%x\n", r[0], r[1]);
        if (r[1]) {wuji_fastrpc_stats[3] = (int32_t)r[1]; break;}
        gL->listener = r[0];
        invoke(CallRegister, gL->listener, 0x02000000, 0);
        break;
    }
    case CallNext: {
        uint32_t r[4];   /* context, handle, scalars, length of the packed inputs */
        fromDevice(r, c->outAt[2], 16);
        wuji_fastrpc_stats[0] = 5;
        gL->dspContext = r[0];
        if (r[3] > kPacked) {
            WUJI_LOG("wuji fastrpc: call of handle 0x%x scalars 0x%x with %u bytes is too long\n", r[1], r[2], r[3]);
            gL->answer = (int32_t)0x8000040eu;
            gL->answerLength = 0;
        } else {
            fromDevice(gL->in, c->outAt[3], r[3]);
            gL->answer = wuji_fr_dispatch(gL->files, r[1], r[2], (const uint8_t *)gL->in, r[3], (uint8_t *)gL->out, kPacked, &gL->answerLength);
        }
        next();
        break;
    }
    default:
        break;
    }
}

static void receive(void *context, QcomGlinkChannel *channel, const uint8_t *data, uint32_t length)
{
    (void)context; (void)channel;
    uint64_t id;
    int32_t result;
    if (length < 12) return;
    memcpy(&id, data, 8);
    memcpy(&result, data + 8, 4);
    wuji_fastrpc_stats[2] = wuji_fastrpc_stats[2] + 1;
    const unsigned k = (unsigned)(id >> 8 & 0xff) - 1;
    if (k < kCalls && gL->call[k].busy && (gL->call[k].message.context & ~15ull) == (id & ~15ull)) {
        __asm__ volatile("dsb sy" ::: "memory");
        finished(k, result);
        return;
    }
    if (wuji_fastrpc_stats[4] < 8) WUJI_LOG("wuji fastrpc: answer 0x%llx (%d) belongs to no call\n", (unsigned long long)id, result);
    wuji_fastrpc_stats[4] = wuji_fastrpc_stats[4] + 1;
}

static void state(void *context, QcomGlinkChannel *channel, int up)
{
    (void)context; (void)channel;
    WUJI_LOG("wuji fastrpc: link %d\n", up);
    for (unsigned k = 0; k < kCalls; ++k) gL->call[k].busy = gL->call[k].queued = 0;
    wuji_fastrpc_stats[0] = up ? 2 : 1;
    if (!up) return;
    gL->attaches = 0;
    attach();
}

/* Every 3 s: the progress while there is any, and the lookups again (up to 2 minutes) once the DSP has its files. */
static void progress(void)
{
    static uint64_t due;
    static int32_t calls;
    static unsigned quiet, retries;
    uint64_t step;
    const uint64_t now = mach_absolute_time();
    /* wuji perf: wujistore-tcp-2 counted ~185 ADSP doorbells a second with no FastRPC calls (10 Hz accelerometer only); this row
     * splits them by signal next to the GLINK messages, every 30 s, so the next boot names the source. */
    static uint64_t rowDue;
    static uint32_t lastSig[3], lastRx, lastTx;
    if (&wuji_adsp_doorbell_sig && now >= rowDue) {
        uint64_t thirty; nanoseconds_to_absolutetime(30000000000ull, &thirty);
        if (rowDue) {
            const uint32_t s0 = wuji_adsp_doorbell_sig[0], s1 = wuji_adsp_doorbell_sig[1], s2 = wuji_adsp_doorbell_sig[2];
            const uint32_t rx = (uint32_t)native_adsp_stats[9], tx = (uint32_t)native_adsp_stats[10];
            WUJI_LOG("wuji adsp: 30 s: doorbells glink %u smp2p %u other %u; glink messages in %u out %u\n", s0 - lastSig[0],
                     s1 - lastSig[1], s2 - lastSig[2], rx - lastRx, tx - lastTx);
            lastSig[0] = s0; lastSig[1] = s1; lastSig[2] = s2; lastRx = rx; lastTx = tx;
        }
        rowDue = now + thirty;
    }
    if (now < due) return;
    nanoseconds_to_absolutetime(3000000000ull, &step);
    due = now + step;
    if (wuji_fastrpc_stats[0] < 5) return;
    quiet = wuji_fr_file_stats[0] == calls ? quiet + 1 : 0;
    calls = wuji_fr_file_stats[0];
    if (quiet < 2)
        WUJI_LOG("wuji fastrpc: %d calls, %d opens (%d absent), %d reads, %d writes, %d renames, %d refused; %d doorbells\n", calls,
                 wuji_fr_file_stats[1], wuji_fr_file_stats[2], wuji_fr_file_stats[3], wuji_fr_file_stats[4], wuji_fr_file_stats[5],
                 wuji_fr_file_stats[6], native_adsp_stats[2]);
    if (retries < 40 && wuji_sensors_retry()) ++retries;
    volatile int32_t *s = wuji_sensors_stats;
    static int32_t seen;
    static unsigned lines;
    if (lines < 12 && seen != s[1]) {
        ++lines;
        seen = s[1];
        WUJI_LOG("wuji sensors: stage %d, %d messages (%d bad), %d sent (%d refused), %d errors, last result 0x%x, %d lookups, %d accel, %d light, "
                 "%d other\n", s[0], s[1], s[2], s[3], s[4], s[5], (unsigned)s[10], s[6], s[7], s[8], s[12]);
    }
}

void wuji_fastrpc_service(void)
{
    if (!gL || !gL->channel) return;
    if (gL->attachAt && gL->channel->up && mach_absolute_time() >= gL->attachAt) attach();
    push();
    progress();
}

int wuji_fastrpc_wanted(void)
{
    uint32_t flags = 0;
    if (gFiles) return 1;
    if (!PE_parse_boot_argn(kWujiF, &flags, sizeof flags) || !(flags & WUJI_F_SENSORS)) return 0;
    uint8_t *data = 0;
    size_t length = 0;
    const int error = wuji_audio_file(kDir, kFile, &data, &length);
    if (!error) gFiles = wuji_fr_files(data, length);
    WUJI_LOG("wuji fastrpc: sensor registry archive: error %d, %u bytes, %d files\n", error, (unsigned)length, wuji_fr_file_stats[7]);
    if (!error && !gFiles) wuji_audio_file_free(data, length);
    return gFiles != 0;
}

int wuji_fastrpc_start(void *glink, volatile uint8_t *memory, uint64_t pa)
{
    if (gL || !gFiles || !memory || (pa & 4095) || pa + WUJI_FR_WINDOW > 0x100000000ull) return -22;
    gL = (struct Link *)IOMallocZero(sizeof *gL);
    if (!gL) return -12;
    gL->glink = (QcomGlink *)glink;
    gL->va = memory;
    gL->pa = pa;
    gL->files = gFiles;
    /* Each call its own part of the window: register may stay open for ever, next carries the files. */
    for (unsigned k = 0; k < CallNext; ++k) {gL->call[k].base = k * 0x2000; gL->call[k].room = 0x2000;}
    gL->call[CallNext].base = 0x10000;
    gL->call[CallNext].room = WUJI_FR_WINDOW - 0x10000;
    const QcomGlinkClient client = {state, receive};
    gL->channel = qcom_glink_channel(gL->glink, kChannel, kIntentSize, kIntentCount, gL->storage, &client, 0, 0);
    wuji_fastrpc_stats[0] = gL->channel ? 1 : -10;
    return gL->channel ? 0 : -28;
}
