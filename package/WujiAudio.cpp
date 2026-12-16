// SPDX-License-Identifier: BSD-2-Clause-Patent
// wuji audio (wuji-f 0x4): the audio DSP (ADSP, LPASS Q6) of wuji (Lenovo TB324ZC, SM8850 "canoe") and the speaker path behind it.
// Milestone 1: the ADSP started (or found running), SMP2P and GLINK to it, the GPR channel "adsp_apps" up, the DSP's signal processing
// framework (SPF) ready, the two AW882xx amplifiers answering on their I2C bus, the speaker graphs accepted by the DSP. wuji-f 0x400
// goes on, once per boot and with the battery at 30 % or more, to a 1 s 1 kHz tone at -24 dBFS (10 ms ramps, zeros around it) through
// the primary MI2S SD1 and both AW88480 amplifiers (WujiAudioAmp.c: loaded, on, unmuted while zeros stream, polled, muted and down
// before the graph stops, on every path). Bits: WujiAudio.h.
//
// Taken over (reuse, not rewrite):
//   - wuji's WujiSoccp.cpp (itself UniXNU-sheng package/AdspProbe.cpp, whose DSP this is): windows (mapWindow), SMEM under the TCSR
//     mutex (lockSmem, allocItem, item), the crash reason, the survey, serviceSmp2p, serviceGlink, forceOpens (pandora bm_step), waitEvents,
//     startSmp2p, startGlink with its resume of a running remote's indices, and start()'s wait for ready (WujiSoccp.cpp:77-485), with the
//     ADSP's numbers: pid 2, SMP2P 443 in / 429 out, crash item 423, IPCC client 3 (LPASS), as pandora_adsp.c AD_PID, AD_ITEM_P2P_IN/OUT,
//     AD_ITEM_CRASH and sheng's QCOM_IPCC_CLIENT_LPASS. The QcomSmem / QcomSmp2p / QcomGlink libraries are the ones WujiSoccp.cpp links.
//   - UniXNU-sheng package/AudioProbe.cpp: the answer ring, command() (one APM command, its basic result), openGraphs, graphs(), submit,
//     the tone (playTone; its kSine became a 1 kHz -24 dBFS quarter table, b6), the PRM commands from the PRM's own port (i504), the
//     DSP address = PA | stream index << 32 (i491-i495), low DRAM for the buffer because the DSP refuses buffers above 4 GiB (i491-i495).
//   - wuji's TouchProbe.cpp smmuStreams mode 3: the S2CR of the firmware's GPI stream 0xb6 (stage 1 off, stage 2 bypass) copied to a free
//     stream match register for each of the DSP's streams; sheng's lesson that translating contexts for audio streams reset the board.
//
// What differs from WujiSoccp.cpp, and why:
//   - Doorbells from the ADSP are not taken from the IPCC: WujiSoccp.cpp's ipccIrq owns SPI 246 and RECV_ID, and reads and clears every
//     pending id, dropping the ones that are not the SOCCP's. This thread polls the shared memory instead (SMP2P item, GLINK indices): 1 ms
//     while it waits for something, 20 ms while a tone plays, 250 ms when idle. wuji_audio_ipcc_doorbell is the hook WujiSoccp.cpp can call
//     with the ids it does not own (a two-line change, see the notes); then the idle thread sleeps until the DSP rings.
//   - All state is allocated at run time (the kernel's __DATA has no room for GLINK's channel tables twice), strings stay in __DATA_CONST.
//   - SMEM allocation waits until the SOCCP thread is past its own allocations (both use the same TCSR mutex with the same owner value 1,
//     so two apps threads cannot exclude each other through it: a hold by the other apps thread reads back as our own, so neither ever
//     spins on the other - no deadlock, but no exclusion either). A hold by a remote processor (its own owner value) is tried 1000
//     times 10 us apart, never more.
//   - apfs-106 (hang review): the SMEM window, the TCSR mutex and the IPCC page are the same physical pages WujiSoccp.cpp maps (same
//     addresses, same uncached Device attributes, so the second mapping is harmless). The look mode (wuji-f 0x40000) now maps only SMEM
//     and reads it; the mutex and the IPCC page are mapped only on the way to the attach (attachWindows). Every "next:" line is followed
//     by a 1.2 s pause (nextPause), so the disk log (flushed about once a second) names the region before a possible hang.
#include <IOKit/IOLib.h>
#include "WujiLog.h"
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <kern/thread.h>
#include <sys/errno.h>
#include <pexpert/pexpert.h>
extern "C" {
#include "QcomGlink.h"
#include "QcomScm.h"
#include "QcomSmem.h"
#include "QcomSmp2p.h"
#include "WujiAudio.h"
#include "WujiAudioReach.h"
}
#include "AppsSmmuLock.h"

extern "C" volatile int32_t wuji_soccp_stats[16] __attribute__((weak_import));
extern "C" volatile int32_t native_battery_stats[16] __attribute__((weak_import));   // WujiBattery.cpp: [0] 4 published, [1] percent
// BootLog.c prints these (weak there). native_adsp_stats: [0] stage (Stage; negative: the step that failed), [1] last error, [2] DSP
// doorbells forwarded by WujiSoccp.cpp, [3] slave-kernel bits (-1 no item), [4] items (bit 0 SMP2P in 443, 1 out 429, 2 GLINK 478, 3 479,
// 4 480, 8 apps-ADSP partition, 9 global partition), [5] the GLINK descriptor found: our FIFO tail | head << 16, [6] theirs, [7] 1 started by
// us, 2 found running, [8] ms from PAS start to ready, [9] GLINK messages in, [10] out, [11] adsp_apps up | version agreed << 14 | broken
// << 15, [12] channel opens nobody serves, [13] PAS start result, [14] ms from GLINK start to version agreed, [15] SPF queries until ready.
// native_audio_stats (BootLog [audio] row): [0] stage (AudioStage), [1] last DSP status, [2] answers, [3] map handle, [4] buffers sent,
// [5] returned, [6] amplifiers answering, [7] PLL locked, [8] graph steps failed (bit per step), [9] SMMU result, [10] I2C open result,
// [11] PRM results (macro | dcodec << 8 | clock << 16), [12] last opcode, [13] I2C failures, [14] tone starts, [15] ms from thread start to
// SPF ready. native_audio_amps[i]: (addr << 16 | id register), reset pin control << 8 | io, SYSST, script registers << 16 | playing VOL.
extern "C" {
volatile int32_t native_adsp_stats[16];
char native_adsp_text[96];
volatile int32_t native_audio_stats[16];
volatile uint32_t native_audio_amps[6][4];
volatile int32_t native_adsp_audio[8];
void wuji_audio_ipcc_doorbell(uint32_t id);
}

namespace {
#define WA_CONST __attribute__((section("__DATA_CONST,__const")))
#define WA_STR(id, text) static const char id[] WA_CONST = text
WA_STR(kSlaveKernel, "slave-kernel");
WA_STR(kMasterKernel, "master-kernel");
WA_STR(kChannelName, "adsp_apps");
WA_STR(kThreadName, "wuji-audio");
WA_STR(kCrashPrefix, "crash: ");
WA_STR(kOpenPrefix, "open: ");
WA_STR(kBootArg, "wuji-f");
WA_STR(kBatteryArg, "wuji-battery");
WA_STR(kFatalText, "FATAL");
WA_STR(kReadyText, "ready");
WA_STR(kNotReadyText, "not ready");
WA_STR(kUp, "up");
WA_STR(kDown, "down");
WA_STR(kAccepted, "accepted");
WA_STR(kRefused, "REFUSED");
WA_STR(kPlaying, "playing");
WA_STR(kStopping, "stopping");
WA_STR(kDone, "done");
WA_STR(kStopped, "stopped");

enum Stage {StMapped = 1, StSurveyed = 2, StWaited = 3, StSmp2p = 4, StStarted = 5, StReady = 6, StGlink = 7, StChannel = 8, StSpf = 9};
enum AudioStage {AuAmps = 10, AuLook = 11, AuSmmu = 20, AuPins = 21, AuPrm = 30, AuGraphs = 40, AuMapped = 50, AuPlaying = 60,
                 AuToneDone = 70, AuGraphsChecked = 45};

// WujiSoccp.cpp kSmem, kSmemSize, kMutex, kIpcc (wuji DT; pandora_adsp.c agrees).
constexpr uint64_t kSmem = 0x81d00000, kSmemSize = 0x200000, kMutex = 0x1f40000 + 3 * 0x1000, kIpcc = 0x1106000;
// pandora_adsp.c AD_PID 2, AD_ITEM_P2P_IN 443, AD_ITEM_P2P_OUT 429, AD_ITEM_CRASH 423; wuji DT qcom,smp2p-adsp qcom,smem <443 429>,
// remote-pid 2, mboxes <&ipcc 3 2>; adsp glink-edge mboxes <&ipcc 3 0>.
constexpr uint32_t kRemotePid = 2, kItemIn = 443, kItemOut = 429, kItemCrash = 423, kClient = QCOM_IPCC_CLIENT_LPASS;
constexpr uint32_t kItemGlinkDesc = 478, kItemGlinkTx = 479, kItemGlinkRx = 480, kGlinkFifo = 0x4000;
constexpr uint32_t kFatal = 1u << 0, kReady = 1u << 1, kHandover = 1u << 2;   // qcom_q6v5: fatal, ready, handover
constexpr uint32_t kOpenByMs = 5000;
// sheng AudioProbe.cpp kIntentSize, kIntentCount; wuji DT gpr qcom,intents <0x200 0x14>.
constexpr uint32_t kIntentSize = 512, kIntentCount = 20, kRing = 16;
constexpr uint32_t kPort = 0x2001;   // sheng kPort: our GPR port

// The tone: sheng's kPeriodFrames / kSlots / kInFlight / kBufferBytes at 48 kHz stereo. b6 speaker safety: 1 kHz (48 samples a cycle,
// 10 whole cycles a period: every period is DC-free), -24 dBFS, 100 periods = 1 s, the first and the last period ramped (10 ms).
constexpr uint32_t kRate = 48000, kChannels = 2, kPeriodFrames = 480, kSlots = 8, kInFlight = 4, kBufferBytes = 64 * 1024;
constexpr uint32_t kTonePeriods = 100, kTailMs = 120, kBatteryMin = 30, kWriteMs = 30;
// Low DRAM for the DSP's buffer (sheng setupBuffer: the DSP refuses buffers above 4 GiB, and xnu owns only 0x8c0000000 up on wuji).
// 0xAF000000 lies in UEFI's "DBI_Dump" (0xAA980000 + 0x5770000, NoHob), which Android's /memory node gives to the HLOS (0xa5a00000 +
// 0x1e3d0000) and nothing of wuji's boot uses after UEFI: an assumption, logged before the first store.
constexpr uint64_t kBufferPa = 0xaf000000ULL;
// The DSP's audio streams: wuji DT msm-audio-ion iommus <&apps_smmu 0x1001 0x80>, <&apps_smmu 0x1041 0x20>; qcom,smmu-sid-mask 0xf: the
// DSP takes buffer addresses as stream index (0x1001 & 0xf = 1) << 32 | PA, as sheng's client sends them.
constexpr uint64_t kSmmu = 0x15000000;
constexpr uint32_t kDspStreamIndex = 1;
// Primary MI2S: wuji DT canoe_snd qcom,pri-mi2s-gpios: GPIO 122 SCK, 123 DATA0, 124 DATA1, 125 WS, function 1, 8 mA, no pull; sleep:
// GPIO, 2 mA, pull-down, input. The board's ACDB (every speaker graph's I2S sink: sd_line 2) and resourcemanager put the speakers' RX
// on SD1 = GPIO 124 and the amplifiers' V/I feedback (their DATAO) on SD0 = GPIO 123: 123 stays an input in its sleep state.
constexpr unsigned kSck = 122, kSd0 = 123, kSd1 = 124, kWs = 125;

// A quarter of a 1 kHz cycle at 48 kHz, peak 2048 (-24.08 dBFS): round(2048 * sin(2 pi j / 48)), j = 0..12.
const int16_t kQuarter[13] WA_CONST = {0, 267, 530, 784, 1024, 1247, 1448, 1625, 1774, 1892, 1978, 2030, 2048};

struct Window {IOMemoryMap *map; volatile uint8_t *va;};

struct State {
    Window smem, mutex, ipcc, smmu, buffer;
    QcomSmem sm;
    QcomSmemPartition part;
    QcomSmp2p p2p;
    int masterEntry;
    uint32_t slave;
    QcomGlink glink;
    QcomGlinkChannel *channel;
    uint8_t *storage;
    bool glinkStarted, agreedNoted, startedByUs, handedOver;
    uint64_t glinkAt, threadAt;
    uint32_t flags;
    // Answers (sheng's ring, parsed on arrival: the receive callback runs on this thread inside qcom_glink_poll).
    WarAnswer ring[kRing];
    uint32_t ringHead, ringCount, dropped;
    uint32_t token, handle;
    // Tone.
    uint64_t dspAddr;
    uint32_t next, done, inFlight, bits, toneLeft, ampsOn;
    uint64_t doneAt;
};
State *g;
volatile uint32_t gPending;

bool mapWindow(Window &w, uint64_t base, uint64_t size) {
    IODeviceMemory *memory = IODeviceMemory::withRange(base, size);
    w.map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    w.va = w.map ? reinterpret_cast<volatile uint8_t *>(w.map->getVirtualAddress()) : nullptr;
    return w.va != nullptr;
}
uint32_t rd(const Window &w, uint64_t at) {return *reinterpret_cast<volatile uint32_t *>(w.va + at);}
void wr(const Window &w, uint64_t at, uint32_t value) {*reinterpret_cast<volatile uint32_t *>(w.va + at) = value; __asm__ volatile("dsb sy" ::: "memory");}
void fail(int step, int error) {native_adsp_stats[1] = error; native_adsp_stats[0] = -step; WUJI_LOG("audio: adsp step %d failed: %d\n", step, error);}
void stage(int value) {native_adsp_stats[0] = value;}
void afail(int step, int error) {native_audio_stats[1] = error; native_audio_stats[0] = -step; WUJI_LOG("audio: step %d failed: %d\n", step, error);}
void astage(int value) {native_audio_stats[0] = value;}
// review: hides a WA_STR constant from the optimizer, which otherwise folds the short prefixes into __TEXT,__literal8 (16 bytes).
const char *opaque(const char *p) {__asm__ volatile("" : "+r"(p)); return p;}
void note(const char *prefix, const char *text) {
    prefix = opaque(prefix);
    size_t at = 0;
    for (; prefix[at] && at < sizeof native_adsp_text - 1; ++at) native_adsp_text[at] = prefix[at];
    for (size_t i = 0; text[i] && at < sizeof native_adsp_text - 1; ++i) native_adsp_text[at++] = text[i];
    native_adsp_text[at] = 0;
}
// After every "next:" line: the disk log flushes about once a second, so a hang in the access that follows is named on disk.
constexpr uint32_t kNextPauseMs = 1200;
void nextPause() {IOSleep(kNextPauseMs);}
uint64_t nowMs() {uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000000;}
uint64_t msSince(uint64_t t0) {uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns); return ns / 1000000;}

// WujiSoccp.cpp waitEvents: an event (the doorbell hook) or ms milliseconds; returns the event bits.
uint32_t waitEvents(uint32_t ms) {
    uint32_t bits = __atomic_exchange_n(&gPending, 0, __ATOMIC_ACQ_REL);
    if (bits) return bits;
    assert_wait_timeout((event_t)&gPending, THREAD_UNINT, ms, kMillisecondScale);
    bits = __atomic_exchange_n(&gPending, 0, __ATOMIC_ACQ_REL);
    if (bits) {clear_wait(current_thread(), THREAD_AWAKENED); return bits;}
    thread_block(THREAD_CONTINUE_NULL);
    return __atomic_exchange_n(&gPending, 0, __ATOMIC_ACQ_REL);
}

void ring(uint32_t signal) {if (g->ipcc.va) wr(g->ipcc, QCOM_IPCC_SEND, qcom_ipcc_id(kClient, signal));}
void kickGlink(void *) {ring(QCOM_IPCC_SIGNAL_GLINK_QMP);}
void kickSmp2p() {ring(QCOM_IPCC_SIGNAL_SMP2P);}

// ---- SMEM (WujiSoccp.cpp lockSmem / allocItem / item) ----
// Bounded (1000 tries, 10 us apart: 10 ms): a remote processor's hold is never waited out. Owner value 1 (Linux's
// QCOM_MUTEX_APPS_PROC_ID), the same as WujiSoccp.cpp's: see the header for what that means for the two apps threads.
bool lockSmem() {
    if (!g->mutex.va) return false;
    uint32_t seen = 0;
    for (unsigned i = 0; i < 1000; ++i) {
        wr(g->mutex, 0, 1);
        if ((seen = rd(g->mutex, 0)) == 1) return true;
        IODelay(10);
    }
    WUJI_LOG("audio: TCSR mutex held by owner %#x for 10 ms: not taken\n", seen);
    return false;
}
void unlockSmem() {wr(g->mutex, 0, 0);}
int allocItem(uint16_t id, uint32_t size) {
    if (!lockSmem()) return -16;
    const int rc = qcom_smem_alloc(&g->sm, &g->part, id, size);
    unlockSmem();
    return rc == QcomSmemExists ? 0 : rc;
}
volatile uint8_t *item(uint16_t id, uint32_t *size) {
    uint32_t at = 0, bytes = 0;
    if (qcom_smem_find(&g->sm, &g->part, id, &at, &bytes)) return nullptr;
    if (size) *size = bytes;
    return g->smem.va + at;
}

void readCrashReason() {
    QcomSmemPartition global;
    uint32_t at = 0, size = 0;
    if (qcom_smem_partition(&g->sm, QCOM_SMEM_HOST_GLOBAL, QCOM_SMEM_HOST_GLOBAL, &global) ||
        qcom_smem_find(&g->sm, &global, kItemCrash, &at, &size) || !size)
        return;
    char text[80];
    size_t n = 0;
    for (; n < sizeof text - 1 && n < size; ++n) {const char c = (char)g->smem.va[at + n]; if (!c) break; text[n] = c >= 32 && c < 127 ? c : '.';}
    text[n] = 0;
    if (n) {note(kCrashPrefix, text); WUJI_LOG("audio: adsp crash reason \"%s\"\n", text);}
}

// ---- survey (WujiSoccp.cpp survey, the ADSP's items): reads only ----
void survey() {
    int32_t bits = 0;
    if (!qcom_smem_partition(&g->sm, QCOM_SMEM_HOST_APPS, kRemotePid, &g->part)) {
        bits |= 1 << 8;
        const uint16_t ids[5] = {kItemIn, kItemOut, kItemGlinkDesc, kItemGlinkTx, kItemGlinkRx};
        for (unsigned i = 0; i < 5; ++i) if (item(ids[i], nullptr)) bits |= 1 << i;
    }
    QcomSmemPartition global;
    if (!qcom_smem_partition(&g->sm, QCOM_SMEM_HOST_GLOBAL, QCOM_SMEM_HOST_GLOBAL, &global)) bits |= 1 << 9;
    native_adsp_stats[4] = bits;
    native_adsp_stats[3] = -1;
    if (volatile uint8_t *in = (bits & (1 << 8)) ? item(kItemIn, nullptr) : nullptr) {
        QcomSmp2p view = {};
        view.in = reinterpret_cast<volatile uint32_t *>(in);
        view.local_pid = 0; view.remote_pid = kRemotePid;
        const int check = qcom_smp2p_check_in(view.in, 0, kRemotePid);
        const int index = check ? -1 : qcom_smp2p_find_in(&view, kSlaveKernel);
        if (index >= 0) {g->slave = qcom_smp2p_in_value(&view, index); native_adsp_stats[3] = (int32_t)g->slave;}
        WUJI_LOG("audio: adsp smp2p in %08x %08x %08x %08x check %d entry %d\n", view.in[0], view.in[1], view.in[2], view.in[3], check, index);
    }
    uint32_t dsize = 0;
    volatile uint8_t *desc = (bits & (1 << 8)) ? item(kItemGlinkDesc, &dsize) : nullptr;
    if (desc && dsize >= 16) {
        const volatile uint32_t *d = reinterpret_cast<const volatile uint32_t *>(desc);
        native_adsp_stats[5] = (int32_t)((d[0] & 0xffff) | (d[1] & 0xffff) << 16);
        native_adsp_stats[6] = (int32_t)((d[2] & 0xffff) | (d[3] & 0xffff) << 16);
    }
    readCrashReason();
    WUJI_LOG("audio: adsp survey items %#x sk %#x ours %#x theirs %#x\n", (unsigned)bits, (unsigned)native_adsp_stats[3],
             (unsigned)native_adsp_stats[5], (unsigned)native_adsp_stats[6]);
}

// ---- the link (WujiSoccp.cpp serviceSmp2p / serviceGlink / forceOpens, polled) ----
void serviceSmp2p() {
    if (!g->p2p.out) return;
    if (!g->p2p.in) {
        if (volatile uint8_t *in = item(kItemIn, nullptr)) {
            if (qcom_smp2p_check_in(reinterpret_cast<volatile uint32_t *>(in), 0, kRemotePid)) return;   // not written yet
            g->p2p.in = reinterpret_cast<volatile uint32_t *>(in);
        } else {
            return;
        }
    }
    uint32_t value = 0, changed = 0;
    if (qcom_smp2p_service(&g->p2p, kSlaveKernel, &value, &changed)) kickSmp2p();
    g->slave = value;
    native_adsp_stats[3] = (int32_t)value;
    if (changed) WUJI_LOG("audio: adsp slave-kernel %#x (changed %#x)\n", value, changed);
    if (changed & value & kFatal) readCrashReason();
    if ((changed & value & kHandover) && !g->handedOver && g->startedByUs) {
        g->handedOver = true;
        wuji_audio_pas_handover();   // qcom_pas_handover: the proxy votes go back
    }
}

void forceOpens() {
    if (!g->glink.version_agreed || msSince(g->glinkAt) < kOpenByMs) return;
    QcomGlinkChannel *c = g->channel;
    if (!c || c->initiator || c->remote_open || c->up) return;
    c->initiator = 1;
    c->open_sent = 0;
    WUJI_LOG("audio: the ADSP did not open %s: opening it\n", c->name);
}

void serviceGlink() {
    if (!g->glinkStarted) return;
    if (!g->glink.rx.data) {
        uint32_t size = 0;
        if (volatile uint8_t *rx = item(kItemGlinkRx, &size)) qcom_glink_set_rx(&g->glink, rx, size);
    }
    qcom_glink_poll(&g->glink);
    forceOpens();
    const uint32_t up = g->channel && g->channel->up ? 1u : 0u;
    native_adsp_stats[9] = (int32_t)g->glink.rx_messages;
    native_adsp_stats[10] = (int32_t)g->glink.tx_messages;
    native_adsp_stats[11] = (int32_t)(up | (uint32_t)g->glink.version_agreed << 14 | (uint32_t)g->glink.broken << 15);
    native_adsp_stats[12] = (int32_t)g->glink.unknown_opens;
    if (g->glink.unknown_opens && strncmp(native_adsp_text, opaque(kCrashPrefix), 7)) note(kOpenPrefix, g->glink.unknown_names);
    if (g->glink.version_agreed && !g->agreedNoted) {
        g->agreedNoted = true;
        native_adsp_stats[14] = (int32_t)msSince(g->glinkAt);
        WUJI_LOG("audio: adsp GLINK version agreed after %d ms\n", native_adsp_stats[14]);
    }
}

void service() {serviceSmp2p(); serviceGlink();}

// Runs the link until done() holds or ms pass, looking every step ms (or at once when the doorbell hook rings).
template <typename F> bool waitUntil(uint32_t ms, uint32_t step, F done) {
    const uint64_t end = nowMs() + ms;
    for (;;) {
        service();
        if (done()) return true;
        if (nowMs() >= end) return false;
        (void)waitEvents(step);
    }
}

// ---- answers and sends (sheng AudioProbe.cpp dspReceive / nextAnswer / send / command, on one thread) ----
void receive(void *, QcomGlinkChannel *, const uint8_t *data, uint32_t length) {
    WarAnswer a;
    if (wuji_ar_parse(data, length, &a) == WarBad) return;
    native_audio_stats[2] = native_audio_stats[2] + 1;
    native_audio_stats[12] = (int32_t)a.opcode;
    if (g->ringCount == kRing) {g->dropped++; return;}
    g->ring[(g->ringHead + g->ringCount) % kRing] = a;
    g->ringCount++;
}
void channelState(void *, QcomGlinkChannel *c, int up) {WUJI_LOG("audio: channel %s %s\n", c->name, up ? kUp : kDown);}

bool pop(WarAnswer &a) {
    if (!g->ringCount) return false;
    a = g->ring[g->ringHead];
    g->ringHead = (g->ringHead + 1) % kRing;
    g->ringCount--;
    return true;
}
bool nextAnswer(WarAnswer &a, uint32_t ms, uint32_t step) {
    if (pop(a)) return true;
    return waitUntil(ms, step, [&a] {return pop(a);});
}

// One GPR packet out; waits (polling) for a remote intent or FIFO room, up to ms (2 s).
bool send(const uint8_t *packet, uint32_t length, uint32_t ms = 2000) {
    if (!length || !g->channel) return false;
    int rc = QcomGlinkAgain;
    const bool sent = waitUntil(ms, 1, [&] {
        if (!g->channel->up) return false;
        rc = qcom_glink_send(&g->glink, g->channel, packet, length);
        if (rc == QcomGlinkOk) native_adsp_audio[0] = native_adsp_audio[0] + 1;
        else if (rc == QcomGlinkAgain) native_adsp_audio[1] = native_adsp_audio[1] + 1;
        return rc != QcomGlinkAgain;
    });
    if (!sent || rc != QcomGlinkOk) {
        native_adsp_audio[2] = native_adsp_audio[2] + 1;
        native_adsp_audio[7] = (int32_t)length;
        return false;
    }
    serviceGlink();   // push it out now
    return true;
}

void handleWriteDone(const WarAnswer &a);
// sheng command(): sends and waits for the command's basic result (the map: its handle; PRM: its done), buffer answers on the side.
bool command(uint32_t length, const uint8_t *packet, uint32_t opcode) {
    if (!send(packet, length)) return false;
    const uint64_t end = nowMs() + 2000;
    WarAnswer a;
    while (nowMs() < end) {
        if (!nextAnswer(a, 2000, 1)) break;
        if (a.opcode == WAR_OP_MEM_MAP_DONE && opcode == WAR_OP_MEM_MAP) {g->handle = a.handle; native_audio_stats[3] = (int32_t)a.handle; return true;}
        if (a.opcode == WGPR_OP_BASIC_RESULT && a.result_opcode == opcode) {
            native_audio_stats[1] = (int32_t)a.status;
            if (a.status) WUJI_LOG("audio: opcode %#x -> status %#x\n", opcode, a.status);
            return a.status == 0;
        }
        if ((a.opcode == WAR_OP_PRM_REQUEST_DONE && opcode == WAR_OP_PRM_REQUEST) ||
            (a.opcode == WAR_OP_PRM_RELEASE_DONE && opcode == WAR_OP_PRM_RELEASE)) {
            native_audio_stats[1] = (int32_t)a.status;
            return a.status == 0;
        }
        if (a.opcode == WAR_OP_WRITE_DONE) handleWriteDone(a);
    }
    native_audio_stats[1] = -60;
    WUJI_LOG("audio: opcode %#x: no answer\n", opcode);
    return false;
}

// ---- the attach and start (WujiSoccp.cpp startSmp2p / start / startGlink with the ADSP's numbers) ----
// The TCSR mutex page and the apps IPCC page, first touched here (not in the look mode). Same pages as WujiSoccp.cpp's gMutex and
// gIpcc (wuji DT hwlock 3 of syscon@1f40000, qcom,ipcc@1106000), only the apps client's own registers (SEND, RECV_ENABLE) are written.
bool attachWindows() {
    if (g->mutex.va && g->ipcc.va) return true;
    WUJI_LOG("audio: next: TCSR mutex %#llx (bounded tries), IPCC %#llx (SEND, RECV_ENABLE of client %u)\n", kMutex, kIpcc, kClient);
    nextPause();
    return (g->mutex.va || mapWindow(g->mutex, kMutex, 0x1000)) && (g->ipcc.va || mapWindow(g->ipcc, kIpcc, 0x1000));
}

bool startSmp2p() {
    if (!attachWindows()) {fail(StSmp2p, -12); return false;}
    int rc = allocItem(kItemOut, QCOM_SMP2P_ITEM_BYTES);
    uint32_t size = 0;
    volatile uint8_t *out = rc ? nullptr : item(kItemOut, &size);
    if (!out || size < QCOM_SMP2P_ITEM_BYTES) {fail(StSmp2p, rc ? rc : -5); return false;}
    qcom_smp2p_init_out(&g->p2p, reinterpret_cast<volatile uint32_t *>(out), 0, kRemotePid);
    g->masterEntry = qcom_smp2p_add_entry(&g->p2p, kMasterKernel);
    // RECV_ENABLE of the DSP's two doorbells: RECV_ID shows only enabled ids, so WujiSoccp.cpp's ipccIrq can forward them (hook).
    wr(g->ipcc, QCOM_IPCC_RECV_ENABLE, qcom_ipcc_id(kClient, QCOM_IPCC_SIGNAL_SMP2P));
    wr(g->ipcc, QCOM_IPCC_RECV_ENABLE, qcom_ipcc_id(kClient, QCOM_IPCC_SIGNAL_GLINK_QMP));
    kickSmp2p();
    stage(StSmp2p);
    serviceSmp2p();
    WUJI_LOG("audio: adsp slave-kernel %#x at attach (%s)\n", g->slave,
             (g->slave & kFatal) ? kFatalText : (g->slave & kReady) ? kReadyText : kNotReadyText);
    return true;
}

// qcom_pas_start + qcom_q6v5_wait_for_start: up to 5 s for ready, fatal failing at once; unwind as qcom_pas_start does.
bool startDsp() {
    const uint64_t t = mach_absolute_time();
    const int rc = wuji_audio_pas_start();
    native_adsp_stats[13] = rc;
    if (rc) {fail(StStarted, rc); return false;}
    g->startedByUs = true;
    native_adsp_stats[7] = 1;
    stage(StStarted);
    const bool came = waitUntil(5000, 1, [] {return (g->slave & (kReady | kFatal)) != 0;});
    native_adsp_stats[8] = (int32_t)msSince(t);
    WUJI_LOG("audio: adsp started, slave-kernel %#x after %d ms\n", g->slave, native_adsp_stats[8]);
    if (!came || (g->slave & kFatal)) {
        readCrashReason();
        wuji_audio_pas_stop();
        fail(StReady, came ? -14 : -60);
        return false;
    }
    if ((g->slave & kHandover) && !g->handedOver) {g->handedOver = true; wuji_audio_pas_handover();}
    return true;
}

bool startGlink() {
    uint32_t dsize = 0, was[4] = {0, 0, 0, 0};
    volatile uint8_t *old = item(kItemGlinkDesc, &dsize);
    if (old && dsize >= 16)
        for (unsigned i = 0; i < 4; ++i) was[i] = reinterpret_cast<const volatile uint32_t *>(old)[i];
    int rc = allocItem(kItemGlinkDesc, 32);
    if (!rc) rc = allocItem(kItemGlinkTx, kGlinkFifo);
    uint32_t size = 0;
    volatile uint8_t *desc = item(kItemGlinkDesc, &dsize), *txf = item(kItemGlinkTx, &size);
    if (rc || !desc || !txf || dsize < 32) {fail(StGlink, rc ? rc : -2); return false;}
    volatile uint32_t *d = reinterpret_cast<volatile uint32_t *>(desc);
    const QcomGlinkFifo tx = {&d[1], &d[0], txf, size}, rx = {&d[3], &d[2], nullptr, 0};
    qcom_glink_init(&g->glink, tx, rx, kickGlink, nullptr);
    if (old && !g->startedByUs) {   // WujiSoccp.cpp startGlink: a running remote keeps its session's indices
        const bool keep = was[2] < kGlinkFifo && !(was[2] & 7u);
        d[1] = d[0];
        d[2] = keep ? was[2] : d[3];
        __asm__ volatile("dsb sy" ::: "memory");
        WUJI_LOG("audio: adsp GLINK resumed: ours %u/%u theirs %u/%u\n", d[0], d[1], d[2], d[3]);
    }
    g->storage = static_cast<uint8_t *>(IOMallocData((vm_size_t)kIntentSize * kIntentCount));
    const QcomGlinkClient client = {channelState, receive};   // copied into the channel (WujiSoccp.cpp applyClients' glue)
    g->channel = g->storage ? qcom_glink_channel(&g->glink, kChannelName, kIntentSize, kIntentCount, g->storage, &client, nullptr, 0) : nullptr;
    if (!g->channel) {fail(StGlink, -12); return false;}
    g->glinkAt = mach_absolute_time();
    g->glinkStarted = true;
    stage(StGlink);
    serviceGlink();
    return true;
}

// sheng gpr_spf_*: GET_SPF_STATE every 100 ms until the APM says 1 (ready), up to 15 s.
bool spfReady() {
    uint8_t b[WGPR_HEADER_BYTES];
    for (uint32_t q = 1; q <= 150; ++q) {
        native_adsp_stats[15] = (int32_t)q;
        if (!send(b, wuji_gpr_spf_query(b, sizeof b, kPort, ++g->token))) return false;
        WarAnswer a;
        const uint64_t end = nowMs() + 100;
        for (uint64_t now = nowMs(); now < end && nextAnswer(a, (uint32_t)(end - now), 1); now = nowMs()) {
            if (a.opcode == WGPR_OP_APM_SPF_STATE && a.status == 1) return true;
        }
    }
    return false;
}

// ---- the speaker path (sheng AudioProbe.cpp setupSmmu / setupBuffer / setupPins / openGraphs / graphs / submit / playTone) ----
// TouchProbe.cpp smmuStreams mode 3 for the DSP's two streams. 0: matched (or already were) | bit per stream written << 4; negative errors.
int smmuStreams() {
    WUJI_LOG("audio: next: apps SMMU %#llx (sCR0, SMR/S2CR reads)\n", kSmmu);
    nextPause();
    if (!mapWindow(g->smmu, kSmmu, 0x1000)) return -12;
    const uint32_t scr0 = rd(g->smmu, 0);
    uint32_t nsmr = rd(g->smmu, 0x20) & 0xff;
    if (nsmr > 128) nsmr = 128;   // review: SMMUv2 has at most 128 groups; S2CR 0xc00 + 4 * i must stay inside the 4 KiB window
    WUJI_LOG("audio: smmu sCR0=%#x NSMR %u\n", scr0, nsmr);
    uint32_t s2cr = 0;
    bool found = false;
    for (uint32_t i = 0; i < nsmr && !found; i++) {
        const uint32_t smr = rd(g->smmu, 0x800 + 4 * i);
        if ((smr & 0x80000000u) && ((0xb6u ^ smr) & ~(smr >> 16) & 0x7fff) == 0) {s2cr = rd(g->smmu, 0xc00 + 4 * i); found = true;}
    }
    if (!found) return -2;
    static const uint16_t sid[2][2] WA_CONST = {{0x1001, 0x80}, {0x1041, 0x20}};
    int result = 0;
    // The free-SMR pick and its writes under the apps-SMMU lock (sheng AudioProbe.cpp setupSmmu): touch and Wi-Fi pick too.
    AppsSmmuLock smmuGuard;
    if (!smmuGuard.ready()) return -12;
    for (unsigned s = 0; s < 2; ++s) {
        const uint32_t id = sid[s][0], mask = sid[s][1];
        uint32_t i, freei = ~0u;
        for (i = 0; i < nsmr; i++) {
            const uint32_t smr = rd(g->smmu, 0x800 + 4 * i);
            if (!(smr & 0x80000000u)) {if (freei == ~0u) freei = i; continue;}
            if (((id ^ smr) & ~((smr >> 16) | mask) & 0x7fff) == 0) break;   // an SMR that already takes some of these streams
        }
        if (i < nsmr) {
            WUJI_LOG("audio: sid %#x/%#x already matched by SMR %u (%#x, S2CR %#x)\n", id, mask, i, rd(g->smmu, 0x800 + 4 * i), rd(g->smmu, 0xc00 + 4 * i));
            continue;
        }
        if (freei == ~0u) return -3;
        WUJI_LOG("audio: next: SMR %u = sid %#x mask %#x -> S2CR %#x\n", freei, id, mask, s2cr);
        nextPause();
        wr(g->smmu, 0xc00 + 4 * freei, s2cr);
        wr(g->smmu, 0x800 + 4 * freei, 0x80000000u | mask << 16 | id);
        result |= 1 << (4 + s);
    }
    return result;
}

bool setupBuffer() {
    WUJI_LOG("audio: next: buffer %#llx + %#x (low DRAM, Device mapping)\n", kBufferPa, kBufferBytes);
    nextPause();
    if (!mapWindow(g->buffer, kBufferPa, kBufferBytes)) return false;
    for (uint32_t o = 0; o < kBufferBytes; o += 4) *reinterpret_cast<volatile uint32_t *>(g->buffer.va + o) = 0;
    __asm__ volatile("dsb sy" ::: "memory");
    g->dspAddr = kBufferPa | (uint64_t)kDspStreamIndex << 32;
    return true;
}

uint32_t periodBytes() {return kPeriodFrames * kChannels * 2;}   // the stream is always 16-bit; the converter widens for 32-bit slots

bool openGraphs(const WarFormat &stream, const WarFormat &dev) {
    uint8_t b[WGPR_MAX_PACKET];
    static const WarI2s i2s WA_CONST = {WAR_I2S_PRIMARY, WAR_I2S_SD1, WAR_WS_INTERNAL};   // the ACDB's speaker sink: SD1
    int failed = 0;
    if (!command(wuji_ar_open_speaker_device(b, sizeof b, kPort, ++g->token), b, WAR_OP_GRAPH_OPEN)) failed |= 1;
    if (!failed && !command(wuji_ar_config_speaker_device(b, sizeof b, kPort, ++g->token, &dev, &i2s), b, WAR_OP_SET_CFG)) failed |= 2;
    if (!failed && !command(wuji_ar_open_playback_stream(b, sizeof b, kPort, ++g->token), b, WAR_OP_GRAPH_OPEN)) failed |= 4;
    if (!failed && !command(wuji_ar_config_playback_stream(b, sizeof b, kPort, ++g->token, &stream, &dev), b, WAR_OP_SET_CFG)) failed |= 8;
    if (!failed && !command(wuji_ar_config_playback_shmem(b, sizeof b, kPort, ++g->token, &stream), b, WAR_OP_SET_CFG)) failed |= 16;
    native_audio_stats[8] = failed;
    return !failed;
}

// sheng graphs(): the device subgraph first, but the stream first when stopping (and closing).
bool graphs(uint32_t opcode) {
    uint8_t b[WGPR_MAX_PACKET];
    const bool streamFirst = opcode == WAR_OP_GRAPH_STOP || opcode == WAR_OP_GRAPH_CLOSE;
    const uint32_t first = streamFirst ? WAR_SG_PLAY : WAR_SG_SPEAKER, second = streamFirst ? WAR_SG_SPEAKER : WAR_SG_PLAY;
    const bool a = command(wuji_ar_graph_command(b, sizeof b, kPort, ++g->token, opcode, first), b, opcode);
    const bool c = command(wuji_ar_graph_command(b, sizeof b, kPort, ++g->token, opcode, second), b, opcode);
    return a && c;
}

// One sample of the 1 kHz cycle (k = 0..47) from the quarter table.
int32_t sine(uint32_t k) {
    return k <= 12 ? kQuarter[k] : k <= 24 ? kQuarter[24 - k] : k <= 36 ? -kQuarter[k - 24] : -kQuarter[48 - k];
}
// Fills slot n % kSlots with the next period, using aligned 32-bit stores (Device memory), then sends it: a tone period while
// toneLeft counts down (the first ramped up, the last down), zeros otherwise.
bool submit() {
    uint8_t b[WGPR_MAX_PACKET];
    const uint32_t slot = g->next % kSlots, bytes = periodBytes();
    volatile uint32_t *dst = reinterpret_cast<volatile uint32_t *>(g->buffer.va + slot * bytes);
    const uint32_t left = g->toneLeft;
    for (uint32_t i = 0; i < kPeriodFrames; ++i) {
        int32_t v = 0;
        if (left) {
            const uint32_t gain = left == kTonePeriods ? i : left == 1 ? kPeriodFrames - 1 - i : kPeriodFrames;
            v = sine(i % 48) * (int32_t)gain / (int32_t)kPeriodFrames;
        }
        const uint32_t s16 = (uint16_t)(int16_t)v;
        dst[i] = s16 | s16 << 16;
    }
    if (left) g->toneLeft = left - 1;
    __asm__ volatile("dsb sy" ::: "memory");
    // While an amplifier is on a write may not block the status reads: kWriteMs, then the caller mutes.
    if (!send(b, wuji_ar_write(b, sizeof b, kPort, g->next, g->dspAddr + slot * bytes, g->handle, bytes), g->ampsOn ? kWriteMs : 2000))
        return false;
    native_audio_stats[4] = native_audio_stats[4] + 1;
    g->next++;
    g->inFlight++;
    return true;
}
void handleWriteDone(const WarAnswer &a) {
    if (g->inFlight) g->inFlight--;
    g->done++;
    g->doneAt = nowMs();
    native_audio_stats[5] = native_audio_stats[5] + 1;
    if (a.status) native_audio_stats[1] = (int32_t)a.status;
}
// Keeps kInFlight periods queued for ms milliseconds. While an amplifier is on, its status is read on entry and then every 50 ms
// (b6: at most 100 ms apart; every step between two reads is bounded: one write of at most kWriteMs, or a 20 ms answer wait). False
// at once on an amplifier fault, a write that fails or is refused, or no buffer returned for 200 ms: the caller mutes.
bool play(uint32_t ms) {
    const uint64_t end = nowMs() + ms;
    uint64_t checked = 0;
    g->doneAt = nowMs();
    while (nowMs() < end) {
        if (g->ampsOn && nowMs() - checked >= 50) {
            checked = nowMs();
            if (wuji_audio_amp_check()) return false;
        }
        if (nowMs() - g->doneAt > 200) {WUJI_LOG("audio: no buffer back for 200 ms\n"); return false;}
        if (g->inFlight < kInFlight) {
            if (!submit()) {WUJI_LOG("audio: write not sent\n"); return false;}
            continue;
        }
        WarAnswer a;
        if (!nextAnswer(a, 20, 2)) continue;
        if (a.opcode == WAR_OP_WRITE_DONE) handleWriteDone(a);
        else if (a.opcode == WGPR_OP_BASIC_RESULT && a.status) {   // a command the DSP refused
            WUJI_LOG("audio: opcode %#x refused: %#x\n", a.result_opcode, a.status);
            native_audio_stats[1] = (int32_t)a.status;
            if (a.result_opcode == WAR_OP_WRITE) return false;
        }
    }
    return true;
}

// The PRM's votes and the bit clock, from the PRM's own port (sheng micPrm, i504). Non-fatal: the I2S endpoint may vote itself.
void prm(bool on, uint32_t bitHz) {
    uint8_t b[WGPR_MAX_PACKET];
    const uint32_t op = on ? WAR_OP_PRM_REQUEST : WAR_OP_PRM_RELEASE;
    auto run = [&](uint32_t n) -> uint32_t {
        native_audio_stats[1] = -1;
        if (command(n, b, op)) return 0;
        return native_audio_stats[1] == -1 || native_audio_stats[1] == -60 ? 0xffu : ((uint32_t)native_audio_stats[1] & 0xffu) | 0x80u;
    };
    uint32_t r = 0;
    if (on) {
        r |= run(wuji_ar_prm_vote(b, sizeof b, WAR_PRM_IID, ++g->token, WAR_HW_MACRO, 1));
        r |= run(wuji_ar_prm_vote(b, sizeof b, WAR_PRM_IID, ++g->token, WAR_HW_DCODEC, 1)) << 8;
        r |= run(wuji_ar_prm_clock(b, sizeof b, WAR_PRM_IID, ++g->token, WAR_CLK_PRI_MI2S_IBIT, bitHz, WAR_CLK_ATTR_COUPLE_NO)) << 16;
        native_audio_stats[11] = (int32_t)r;
        WUJI_LOG("audio: PRM votes and %u Hz bit clock -> %#x\n", bitHz, r);
    } else {
        (void)run(wuji_ar_prm_clock(b, sizeof b, WAR_PRM_IID, ++g->token, WAR_CLK_PRI_MI2S_IBIT, 0, 0));
        (void)run(wuji_ar_prm_vote(b, sizeof b, WAR_PRM_IID, ++g->token, WAR_HW_DCODEC, 0));
        (void)run(wuji_ar_prm_vote(b, sizeof b, WAR_PRM_IID, ++g->token, WAR_HW_MACRO, 0));
    }
}

// Milestone 1 (and the tone's fallback): the DSP takes the graphs (modules, I2S interface, formats) and closes them again; no
// hardware runs.
void checkGraphs(const WarFormat &stream, const WarFormat &dev) {
    const bool ok = openGraphs(stream, dev);
    graphs(WAR_OP_GRAPH_CLOSE);
    WUJI_LOG("audio: graphs %s (failed steps %#x)\n", ok ? kAccepted : kRefused, native_audio_stats[8]);
    if (ok) astage(AuGraphsChecked); else afail(AuGraphs, native_audio_stats[1]);
}

// The I2S pins: SCK and WS as Android's active state (function 1, 8 mA, no pull), SD1 the same at 2 mA (b6: the first run bounds the
// current into a wrongly driven line); SD0 in Android's sleep state (GPIO input, pull-down, 2 mA), never driven. off: all back to sleep.
void pins(bool on) {
    wuji_audio_gpio(kSd0, 0, 1, 2, -1);
    wuji_audio_gpio(kSck, on ? 1 : 0, on ? 0 : 1, on ? 8 : 2, -1);
    wuji_audio_gpio(kWs, on ? 1 : 0, on ? 0 : 1, on ? 8 : 2, -1);
    wuji_audio_gpio(kSd1, on ? 1 : 0, on ? 0 : 1, 2, -1);
}

void speaker() {
    const bool tone = (g->flags & WUJI_F_AUDIO_TONE) != 0;
    g->bits = (g->flags & WUJI_F_AUDIO_32) ? 32 : 16;
    static const WarFormat stream WA_CONST = {kRate, 16, kChannels};
    WarFormat dev = {kRate, 16, kChannels};
    dev.bits = (uint16_t)g->bits;
    if (!tone) {checkGraphs(stream, dev); return;}
    // b6: once per boot (this thread runs speaker() once; the count is the guard), the battery at kBatteryMin % or more (BOP and the
    // boost run from VBAT), and both amplifiers' scripts written and read back before anything clocks: otherwise the silent check.
    const int32_t state = &native_battery_stats ? native_battery_stats[0] : -1, percent = state == 4 ? native_battery_stats[1] : -1;
    if (native_audio_stats[14] || percent < (int32_t)kBatteryMin) {
        WUJI_LOG("audio: tone skipped: battery %d%% (state %d), tones %d\n", percent, state, native_audio_stats[14]);
        checkGraphs(stream, dev);
        return;
    }
    const unsigned scripts = wuji_audio_amp_load();
    const unsigned loaded = scripts ? wuji_audio_amp_power(WUJI_AMP_LOAD) : 0;
    WUJI_LOG("audio: amplifiers loaded %#x (scripts %#x)\n", loaded, scripts);
    if (!loaded) {checkGraphs(stream, dev); return;}
    const int smmu = smmuStreams();
    native_audio_stats[9] = smmu;
    if (smmu < 0) {afail(AuSmmu, smmu); return;}
    astage(AuSmmu);
    if (!setupBuffer()) {afail(AuMapped, -12); return;}
    pins(true);
    astage(AuPins);
    const uint32_t bitHz = kRate * kChannels * g->bits;
    prm(true, bitHz);
    astage(AuPrm);
    uint8_t b[WGPR_MAX_PACKET];
    if (!openGraphs(stream, dev)) {
        afail(AuGraphs, native_audio_stats[1]);
    } else if (astage(AuGraphs), !command(wuji_ar_map(b, sizeof b, kPort, ++g->token, g->dspAddr, kBufferBytes), b, WAR_OP_MEM_MAP)) {
        afail(AuMapped, native_audio_stats[1]);
    } else if (astage(AuMapped), graphs(WAR_OP_GRAPH_PREPARE) && graphs(WAR_OP_GRAPH_START)) {
        native_audio_stats[14] = native_audio_stats[14] + 1;
        g->next = g->done = g->inFlight = g->toneLeft = g->ampsOn = 0;
        // Zeros first: the bit clock runs before the PLLs lock, and HMUTE goes off only while zeros stream. "Stream" is proven, not
        // assumed: the DSP has returned zero periods before the power-up, and one of the periods sent in the last zeros window before
        // the unmute (returns come in order, so done > first means a buffer sent in that window came back).
        bool ok = play(100) && g->done > 0;
        if (ok) g->ampsOn = wuji_audio_amp_power(WUJI_AMP_ON);
        const uint32_t first = g->next;
        ok = ok && g->ampsOn && play(60) && g->done > first;
        // Every slot queued with zeros (80 ms; play() reuses a slot only after its return) so the unmute (~16 ms an amplifier) runs
        // well inside streaming zeros, not into an underrun.
        while (ok && g->inFlight < kSlots) ok = submit();
        const unsigned on = g->ampsOn, unmuted = ok ? wuji_audio_amp_power(WUJI_AMP_UNMUTE) : 0;
        ok = ok && unmuted == on;                   // all on, or none plays
        WUJI_LOG("audio: amplifiers on %#x unmuted %#x (zeros returned %u, window from %u): %s\n", on, unmuted, g->done, first,
                 ok ? kPlaying : kStopping);
        if (ok) {
            astage(AuPlaying);
            g->toneLeft = kTonePeriods;
            ok = play(kTonePeriods * 10 + kTailMs);  // the tone, then zeros through the queue
        }
        (void)wuji_audio_amp_power(WUJI_AMP_DOWN);   // muted and down before the graph stops, on every path
        g->ampsOn = 0;
        graphs(WAR_OP_GRAPH_STOP);
        WUJI_LOG("audio: tone %s: sent %d returned %d status %d\n", ok ? kDone : kStopped, native_audio_stats[4],
                 native_audio_stats[5], native_audio_stats[1]);
        if (ok) astage(AuToneDone); else afail(AuPlaying, native_audio_stats[1]);
    } else {
        afail(AuPlaying, native_audio_stats[1]);
    }
    (void)wuji_audio_amp_power(WUJI_AMP_DOWN);       // nothing to do unless an amplifier is still on
    graphs(WAR_OP_GRAPH_CLOSE);
    prm(false, 0);
    pins(false);
}

// Waits (up to 60 s) for the SOCCP thread to be past its SMEM allocations: same TCSR mutex, same owner value.
// review: WujiSoccp.cpp's stages are not monotonic: with wuji-battery=3 start() sets StStart (8) before ping (5) and startGlink (6,
// its last allocation), so "stage >= 6" let 8 through before the GLINK items were made; only 6 (StGlink) and 7 (StChannel) mean done.
// wuji-battery below 2 (the existing argument, read only) never allocates: no wait (its survey parks at stage 2 for good).
void waitSoccp() {
    if (!&wuji_soccp_stats) return;
    uint32_t battery = 0;
    PE_parse_boot_argn(kBatteryArg, &battery, sizeof battery);
    if (battery < 2) return;
    for (unsigned s = 0; s < 600; ++s) {
        const int32_t st = wuji_soccp_stats[0];
        if (st == 0 || st < 0 || st == 6 || st == 7) return;
        IOSleep(100);
    }
    WUJI_LOG("audio: SOCCP thread still at stage %d: going on\n", wuji_soccp_stats[0]);
}

void audioThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), kThreadName);
    g->threadAt = mach_absolute_time();
    const bool look = (g->flags & WUJI_F_AUDIO_LOOK) != 0;
    // Reads only until the attach: the SMEM window (WujiSoccp.cpp reads the same one at the same time without harm).
    WUJI_LOG("audio: next: SMEM %#llx + %#llx (survey: header, partitions, items; reads only)\n", kSmem, kSmemSize);
    nextPause();
    if (!mapWindow(g->smem, kSmem, kSmemSize)) {
        fail(StMapped, -12);
        return;
    }
    g->sm = {g->smem.va, (uint32_t)kSmemSize};
    stage(StMapped);
    survey();
    stage(StSurveyed);
    // No RPMh vote, no reset pulse: the reset pins read and released (apfs-111 read id 0 with them untouched), then the
    // amplifiers' bus: its pins muxed if still GPIOs, the wrapper 1 clock vote (taken back after), SE4 read once its branches report
    // on, FIFO mode (GeniI2c.c), then the id reads.
    if (look) {
        const unsigned seen = wuji_audio_amp_probe();
        astage(AuLook);
        WUJI_LOG("audio: amplifiers answering %#x\n", seen);
        return;
    }
    // review: the Data volume first, then the SOCCP thread's SMEM allocations, then the amplifiers. The draft probed the amplifiers
    // (two RPMh VRM votes) at once and checked the SOCCP stage before it: wuji_soccp_stats[0] is still 0 because the SOCCP thread
    // was created a moment earlier. The RPMh votes no longer need this wait (every voter shares Sm8850Platform/Sm8850Rpmh.c's
    // lock); our SMEM allocations still do (same TCSR mutex, same owner value as the SOCCP thread). Bounded: 600 s, then 60 s.
    const bool files = wuji_audio_files_ready(600) == 0;
    waitSoccp();
    const unsigned amps = wuji_audio_amp_probe();
    astage(AuAmps);
    WUJI_LOG("audio: amplifiers answering %#x\n", amps);
    if (!(native_adsp_stats[4] & (1 << 8))) {fail(StSmp2p, -19); return;}   // no apps-ADSP partition
    if (!(g->slave & kReady) && !files) {fail(StWaited, EAGAIN); return;}
    stage(StWaited);
    if (!startSmp2p()) return;
    if (g->slave & kReady) {
        native_adsp_stats[7] = 2;
        WUJI_LOG("audio: adsp already running: attached\n");
    } else if (!startDsp()) {
        return;
    }
    stage(StReady);
    if (!startGlink()) return;
    if (!waitUntil(60000, 1, [] {return g->channel->up != 0;})) {fail(StChannel, -60); return;}
    stage(StChannel);
    if (!spfReady()) {fail(StSpf, -60); return;}
    native_audio_stats[15] = (int32_t)msSince(g->threadAt);
    stage(StSpf);
    WUJI_LOG("audio: SPF ready after %d ms\n", native_audio_stats[15]);
    speaker();
    // From here the link is kept alive (the DSP's messages read, SMP2P answered): every 250 ms, or at once when WujiSoccp.cpp forwards
    // one of the DSP's doorbells.
    for (;;) {
        (void)waitEvents(250);
        service();
        WarAnswer a;
        while (pop(a)) {}
    }
}
}  // namespace

// The DSP's doorbells, from whoever reads the IPCC (WujiSoccp.cpp's ipccIrq, interrupt context): wake the thread, nothing else.
extern "C" void wuji_audio_ipcc_doorbell(uint32_t id) {
    if (!g || (id >> 16) != kClient) return;   // review: nothing at all while wuji-f 0x4 is clear
    native_adsp_stats[2] = native_adsp_stats[2] + 1;
    __atomic_fetch_or(&gPending, 1u, __ATOMIC_RELEASE);
    thread_wakeup((event_t)&gPending);
}

// LegacyDisplayProbe.cpp, after wuji_battery_start(): nothing unless wuji-f has WUJI_F_AUDIO.
extern "C" void wuji_audio_start(void) {
    uint32_t flags = 0;
    if (!PE_parse_boot_argn(kBootArg, &flags, sizeof flags) || !(flags & WUJI_F_AUDIO) || g) return;
    State *s = static_cast<State *>(IOMallocZero(sizeof(State)));
    if (!s) {fail(StMapped, -12); return;}
    s->flags = flags;
    s->masterEntry = -1;
    g = s;
    thread_t thread = nullptr;
    if (kernel_thread_start(audioThread, nullptr, &thread) != KERN_SUCCESS) {fail(StMapped, -7); return;}
    thread_deallocate(thread);
}
