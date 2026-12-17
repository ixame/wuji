/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* wuji's VPU platform for the QcomIris driver: UniXNU-sheng package/VideoProbe.cpp (639d6a0) on the SM8850's iris 4 ("vpu40_2v").
 * What differs from sheng:
 *   - the clocks and the five power domains (Sm8850Platform/Sm8850VideoCc.c), with the VPU 4 power-off's register halves called here
 *     between them (patches/QcomIris/0001-wuji-vpu4.patch);
 *   - RPMh through the board's one owner (Sm8850Rpmh.c), secure calls through WujiAudioPas.c's serialized path;
 *   - stream IDs 0x1940, 0x1a20, 0x1944 (non-pixel) and 0x1943 (pixel), all into one context bank; the bank and slots by
 *     UniXNU-sm8550-common's Sm8550AppsSmmu.c rules, with WujiWifi.c's downward bank scan;
 *   - nothing is assumed cache coherent (wuji's GPU and Wi-Fi findings): the domain maps normal non-cacheable, and the HFI queues live
 *     in low DRAM mapped as device memory, as the audio and sensor windows do (a kernel allocation mapped uncached stopped the board).
 * Boot argument wuji-video: 0 off, 1 the codec service for VideoToolbox, 2 also powers the core once at start and logs the result. */
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include "AppsSmmuLock.h"
#include "QcomIrisDevice.h"
#include "WujiLog.h"
extern "C" volatile unsigned int wuji_mmio_step;   // 0081: printed with a panic
extern "C" {
#include "QcomMdt.h"
#include "Sm8850Platform/Sm8850Rpmh.h"
#include "Sm8850Platform/Sm8850VideoCc.h"
#include "QcomScm.h"
#include "ArmSmmu4KLive.h"
#include "QcomIrisMmu.h"
int wuji_audio_file(const char *dir, const char *name, uint8_t **data, size_t *size);   // WujiAudioPas.c: a Data addon firmware file
void wuji_audio_file_free(uint8_t *data, size_t size);
void wuji_scm_call(uint32_t svc, uint32_t command, uint32_t arginfo, const uint64_t arguments[4], uint64_t result[2]);
vm_offset_t ml_io_map(vm_offset_t, vm_size_t);
extern "C++" bool iris_media_prepare(void);   // drivers/QcomIris/kernel/IrisMedia.cpp: its tables
int armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *);
int armcpu_spi_mask(uint32_t, bool);
extern volatile int native_gpu_addon_stage;
/* [0] stage (negative: the step that failed), [1] its error, [2] bank | asid << 8 | output bits << 24, [3] interrupts, [4] thread
 * passes, [5] core state, [6] last system error, [7] recoveries, [8] suspends, [9] resumes, [10] firmware load result, [11] videocc
 * failed step | value << 8, [12] SCM x0 of the last failed call, [13] its x1, [14] RPMh resources found (bit 0 mmcx, 1 mxc, 2 MM1),
 * [15] the last table status, [16] bytes mapped / 4 KiB, [17] live buffers. native_video_text: the firmware's image version. */
volatile int32_t native_video_stats[24];
char native_video_text[128];
/* The last buffer the VPU could not be given: [0] how many, [1] its bytes / 4 KiB, [2] the step (1 the memory, 2 wiring it, 3 its
 * translation), [3] the step's result, [4] the physical address bits the VPU's table reaches. */
volatile int32_t native_video_alloc[5];
/* The firmware's last debug messages (log-video=1 asks it for errors, fatal and high ones), newest last. */
char native_video_fw_text[4][100];
volatile uint32_t native_video_fw_lines;
/* Its error messages (VFW_E), whole: the first two kept, then the newest four. */
char native_video_fw_error[6][200];
volatile uint32_t native_video_fw_errors;
}

namespace {
constexpr uint64_t kVpu = QCOM_IRIS_BASE, kCarveout = 0x9a600000, kCarveoutSize = 0x800000;   // wuji DT video_region
constexpr uint64_t kSmmu = 0x15000000, kSmmuSize = 0x100000;
// Low DRAM for the HFI queues and the SFR, below the audio window (WujiAudio.cpp kBufferPa 0xaf000000, whose note says why it is free).
constexpr uint64_t kQueuePa = 0xad000000;
constexpr uint32_t kIntid = 32 + QCOM_IRIS_SPI;
// Android's two operating points on this tablet: 240/360 MHz at MMCX/MXC index 2, 630/1104 MHz at index 8.
constexpr struct sm8850_video_cc_rate kRate = {630000000u, 1104000000u};
constexpr uint32_t kLevelOn = 384;                // RPMH_REGULATOR_LEVEL_TURBO: index 8, Android's for 630 MHz
constexpr unsigned kStreams = 4, kPipes = 2;
constexpr uint16_t kSids[kStreams] = {0x1940, 0x1a20, 0x1944, 0x1943};
constexpr unsigned kPollBudget = 1000;
#define WV_CONST __attribute__((section("__DATA_CONST,__const")))
const char kFwDir[] WV_CONST = "qcom/video", kFwName[] WV_CONST = "vpu40_2v.mbn";

enum Stage {StMapped = 1, StDomain, StQueues, StInterrupt, StThreads, StReady};

struct Window {IOMemoryMap *map; volatile uint8_t *va; uint64_t size;};
bool mapWindow(Window &w, uint64_t base, uint64_t size, IOOptionBits cache = kIOMapInhibitCache)
{
    IODeviceMemory *memory = IODeviceMemory::withRange(base, size);
    w.map = memory ? memory->map(kIOMapAnywhere | cache) : nullptr;
    if (memory) memory->release();
    w.va = w.map ? reinterpret_cast<volatile uint8_t *>(w.map->getVirtualAddress()) : nullptr;
    w.size = size;
    return w.va != nullptr;
}
void barrier() {__asm__ volatile("dsb sy" ::: "memory");}
uint32_t rd(const Window &w, uint64_t at) {return *reinterpret_cast<volatile uint32_t *>(w.va + at);}
void wr(const Window &w, uint64_t at, uint32_t value) {*reinterpret_cast<volatile uint32_t *>(w.va + at) = value; barrier();}
uint64_t nowMs() {uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000000;}
void cleanToPoc(const volatile void *start, size_t length)
{
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const uintptr_t line = static_cast<uintptr_t>(4) << ((ctr >> 16) & 15);
    for (uintptr_t a = reinterpret_cast<uintptr_t>(start) & ~(line - 1); a < reinterpret_cast<uintptr_t>(start) + length; a += line)
        __asm__ volatile("dc civac, %0" :: "r"(a) : "memory");
    barrier();
}
void fail(int step, int error) {native_video_stats[1] = error; native_video_stats[0] = -step;}

// ---- table pages of the VPU domain: one wired page at a time, sorted by physical address ----
struct TablePages {
    struct Page {uint64_t physical; volatile uint64_t *mapping; IOBufferMemoryDescriptor *memory;};
    Page *pages = nullptr;
    size_t count = 0, capacity = 0;
    uint64_t limit = 0;
    ArmSmmu4KTablePages provider = {};
    size_t lowerBound(uint64_t physical) const
    {
        size_t low = 0, high = count;
        while (low < high) {const size_t mid = low + (high - low) / 2; if (pages[mid].physical < physical) low = mid + 1; else high = mid;}
        return low;
    }
    static int allocate(void *cookie, uint64_t *physical, volatile uint64_t **mapping)
    {
        auto *self = static_cast<TablePages *>(cookie);
        if (self->count == self->capacity) {
            const size_t size = self->capacity ? self->capacity * 2 : 64;
            Page *made = IONewData(Page, size);
            if (!made) return 1;
            if (self->count) memcpy(made, self->pages, sizeof(Page) * self->count);
            if (self->pages) IODeleteData(self->pages, Page, self->capacity);
            self->pages = made; self->capacity = size;
        }
        IOBufferMemoryDescriptor *page = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
            (IOOptionBits)kIODirectionInOut | (IOOptionBits)kIOMemoryPhysicallyContiguous, 4096, (self->limit - 1) & ~UINT64_C(4095));
        if (!page) return 1;
        if (page->prepare() != kIOReturnSuccess) {page->release(); return 1;}
        IOByteCount length = 0;
        const addr64_t at = page->getPhysicalSegment(0, &length, kIOMemoryMapperNone);
        void *virt = page->getBytesNoCopy();
        if (!at || (at & 4095) || at >= self->limit || length < 4096 || !virt) {page->complete(); page->release(); return 1;}
        memset(virt, 0, 4096);
        cleanToPoc(virt, 4096);
        const size_t i = self->lowerBound(at);
        memmove(self->pages + i + 1, self->pages + i, sizeof(Page) * (self->count - i));
        self->pages[i] = {at, static_cast<volatile uint64_t *>(virt), page};
        ++self->count;
        *physical = at; *mapping = static_cast<volatile uint64_t *>(virt);
        return 0;
    }
    static volatile uint64_t *find(void *cookie, uint64_t physical)
    {
        auto *self = static_cast<TablePages *>(cookie);
        const size_t i = self->lowerBound(physical);
        return i < self->count && self->pages[i].physical == physical ? self->pages[i].mapping : nullptr;
    }
    static int overlaps(void *cookie, uint64_t physical, uint64_t bytes)
    {
        auto *self = static_cast<TablePages *>(cookie);
        if (!bytes || !self->count) return 0;
        const size_t i = self->lowerBound(physical > 4095 ? physical - 4095 : 0);
        return i < self->count && self->pages[i].physical < physical + bytes;
    }
};
// The apps SMMU walks its tables without snooping: a changed page is cleaned to the point of coherency.
int publishTable(void *, volatile uint64_t *page, size_t bytes) {cleanToPoc(page, bytes); return 0;}

struct Video {
    Window vpu, gcc, videocc, smmu, queues;
    IOLock *lock;
    struct qcom_iris_core core;
    struct qcom_iris_vpu_io vpuIo;
    struct sm8850_video_cc_io ccIo;
    struct sm8850_video_cc_state cc;
    unsigned bank, asid, slots[kStreams];
    uint64_t carveout;
    struct qcom_iris_mmu mmu;
    TablePages tables;
    uint32_t queueIova;
    bool booted;
    bool voted, ready, initSignalled;
    IOSimpleLock *irqLock;
    unsigned irqDepth;
    volatile uint32_t irqPending;
    uint64_t suspendAt, recoveryAt;   // 0: none
    uint32_t workPending;
} v;

// ---- register access ----
uint32_t vpuRead(void *, uint32_t offset) {return rd(v.vpu, offset);}
void vpuWrite(void *, uint32_t offset, uint32_t value) {wr(v.vpu, offset, value);}
void delayUs(void *, unsigned us) {IODelay(us);}
uint32_t ccRead(void *, enum sm8850_video_cc_window w, uint32_t offset) {return rd(w == Sm8850VideoGcc ? v.gcc : v.videocc, offset);}
void ccWrite(void *, enum sm8850_video_cc_window w, uint32_t offset, uint32_t value) {wr(w == Sm8850VideoGcc ? v.gcc : v.videocc, offset, value);}
int kitRead32(void *, size_t at, uint32_t *value) {if (at + 4 > v.smmu.size) return 1; *value = rd(v.smmu, at); return 0;}
int kitRead64(void *, size_t at, uint64_t *value)
{
    if (at + 8 > v.smmu.size || (at & 7)) return 1;
    *value = *reinterpret_cast<volatile uint64_t *>(v.smmu.va + at);
    return 0;
}
int kitWrite32(void *, size_t at, uint32_t value) {if (at + 4 > v.smmu.size) return 1; wr(v.smmu, at, value); return 0;}
int kitWrite64(void *, size_t at, uint64_t value)
{
    if (at + 8 > v.smmu.size || (at & 7)) return 1;
    *reinterpret_cast<volatile uint64_t *>(v.smmu.va + at) = value;
    barrier();
    return 0;
}
int kitBarrier(void *) {barrier(); return 0;}

// ---- secure world calls: serialized with the board's other callers (WujiAudioPas.c), busy ones retried ----
bool scm(uint32_t svc, uint32_t command, unsigned count, uint64_t a, uint64_t b = 0, uint64_t c = 0, uint64_t d = 0, bool rwSecond = false)
{
    const uint64_t arguments[4] = {a, b, c, d};
    uint64_t r[2] = {0, 0};
    for (unsigned busy = 0; busy < 20; ++busy) {
        wuji_scm_call(svc, command, qcom_scm_args(count, 0, rwSecond ? QCOM_SCM_RW : 0, 0), arguments, r);
        if ((int32_t)r[0] != QCOM_SCM_V2_EBUSY) break;
        IOSleep(30);
    }
    if (!r[0] && !r[1]) return true;
    native_video_stats[12] = (int32_t)r[0]; native_video_stats[13] = (int32_t)r[1];
    WUJI_LOG("video: scm %#x/%#x -> %#llx %#llx\n", svc, command, r[0], r[1]);
    return false;
}
constexpr uint32_t kSvcBoot = 0x01, kBootSetRemoteState = 0x0a, kSvcMp = 0x0c, kMpVideoVar = 0x08;

// ---- RPMh: MMCX and MXC, the multimedia NoC's video side (MM1) and its way
// into the memory NoC (SH1), as Android votes them for a session. MM0 is the display's own bandwidth vote and stays untouched; raised once, never lowered (the display is on the same rails
// and nothing aggregates votes here) ----
unsigned videoMode;   // the boot argument wuji-video
bool vote()
{
    if (v.voted) return true;
    uint32_t mxc = 0, mmcx = 0;
    const int a = wuji_rpmh_arc("mxc.lvl", kLevelOn, &mxc), b = wuji_rpmh_arc("mmcx.lvl", kLevelOn, &mmcx);
    // CN0: the configuration NoC the core's registers sit on (qhs_venus_cfg). Android votes it when it starts the core; without it
    // a register write at a power-on ended in an SError once (v26m, the preset step, after 13 s off with the GPU busy).
    static const char names[3][4] WV_CONST = {"SH1", "MM1", "CN0"};
    int r[3] = {};
    for (unsigned i = 0; i < 3; ++i) {
        QcomRpmhResource bus = {};
        // BCM_TCS_CMD(commit, valid, vote_x 0, vote_y 1): the enable mask form Android sends for both
        const uint32_t value = 1u << 30 | 1u << 29 | 1u;
        r[i] = wuji_rpmh_find(names[i], &bus);
        if (!r[i]) r[i] = wuji_rpmh_write(&bus.address, &value, 1, nullptr);
        WUJI_LOG("video: %s %#x -> %d\n", names[i], bus.address, r[i]);
    }
    WUJI_LOG("video: mxc index %u -> %d, mmcx index %u -> %d\n", mxc, a, mmcx, b);
    native_video_stats[14] = (a ? 0 : 2) | (b ? 0 : 1) | (r[1] ? 0 : 4) | (r[0] ? 0 : 8);
    v.voted = !a && !b && !r[1];
    return v.voted;
}

// ---- the core's platform ops ----
int ccFailed(const char *what)
{
    native_video_stats[11] = (int32_t)v.cc.failed_at;
    WUJI_LOG("video: %s failed at %#x = %#x\n", what, v.cc.failed_at, v.cc.failed_value);
    return -EIO;
}
int powerOnController(void *)
{
    wuji_mmio_step = 0x100;
    if (!vote()) return -EIO;
    if (!sm8850_video_cc_configure(&v.ccIo, &v.cc, kRate)) return -EINVAL;
    if (sm8850_video_cc_controller_on(&v.ccIo, &v.cc)) return 0;
    const int rc = ccFailed("controller");
    sm8850_video_cc_controller_off(&v.ccIo, &v.cc);
    return rc;
}
int powerOnHardware(void *)
{
    wuji_mmio_step = 0x200;
    const uint32_t efuse = qcom_iris_vpu4_efuse(&v.vpuIo);
    if (efuse >> 27 & 7) {WUJI_LOG("video: blocks missing: efuse %#x\n", efuse); return -ENOTSUP;}
    if (sm8850_video_cc_hardware_on(&v.ccIo, &v.cc)) return 0;
    const int rc = ccFailed("hardware");
    sm8850_video_cc_apv_off(&v.ccIo, &v.cc);
    sm8850_video_cc_hardware_off(&v.ccIo, &v.cc);
    return rc;
}
int setHwmode(void *)
{
    v.booted = true;   // called right after the firmware reported itself up
    qcom_iris_vpu4_bridge_reset(&v.vpuIo);
    return sm8850_video_cc_hardware_mode(&v.ccIo, &v.cc, true) ? 0 : -EIO;
}
// What the core and the SMMU say when the firmware does not answer.
void dump()
{
    static const uint32_t cc[] WV_CONST = {0x807c, 0x8080, 0x80a8, 0x80ac, 0x80f4, 0x80f8, 0x8120, 0x8124, 0x814c, 0x8150,   // power domains
                                           0x8090, 0x80bc, 0x80d0, 0x80e0, 0x8108, 0x8134, 0x8164, 0x8174, 0x8030, 0x8034, 0x8048, 0x804c, 0x8018, 0x801c};
    for (const uint32_t r : cc) WUJI_LOG("video: cc %#x = %#x\n", r, rd(v.videocc, r));
    static const uint32_t regs[] WV_CONST = {0xa0048, 0xa004c, 0xa0050, 0xa0054, 0xa0064, 0xa0068, 0xa005c, 0xa0148, 0xb0000, 0xb000c,
                                             0xb0010, 0xb0054, 0xb0058, 0xb0060, 0xb0078, 0xb0080, 0xb0088, 0xc0014, 0xc0018, 0xe0004, 0xe0030, 0x70};
    for (const uint32_t r : regs) WUJI_LOG("video: reg %#x = %#x\n", r, rd(v.vpu, r));
    const uint32_t pages = 1u << (((rd(v.smmu, 0x24) >> 28) & 7) + 1);
    const uint64_t cb = (uint64_t)(pages + v.bank) * 4096;
    WUJI_LOG("video: smmu gfsr %#x syn %#x %#x %#x; bank sctlr %#x fsr %#x far %#x%08x syn %#x\n", rd(v.smmu, 0x48), rd(v.smmu, 0x50),
             rd(v.smmu, 0x54), rd(v.smmu, 0x58), rd(v.smmu, cb), rd(v.smmu, cb + 0x58), rd(v.smmu, cb + 0x64), rd(v.smmu, cb + 0x60),
             rd(v.smmu, cb + 0x68));
    WUJI_LOG("video: faulting stream %#x\n", rd(v.smmu, 4096 + 0x400 + v.bank * 4));   // CBFRSYNRA
    wr(v.smmu, cb + 0x58, 0xffffffff);
    for (unsigned i = 0; i < (rd(v.smmu, 0x20) & 255); ++i) {
        const uint32_t smr = rd(v.smmu, 0x800 + i * 4);
        if ((smr & 0x80000000u) && ((smr & 0x7f00) == 0x1900 || (smr & 0x7f00) == 0x1a00))
            WUJI_LOG("video: smr[%u] %#x -> %#x\n", i, smr, rd(v.smmu, 0xc00 + i * 4));
    }
    for (uint32_t o = 0; o < 64; o += 16)
        WUJI_LOG("video: sfr %#x: %08x\n", o, *reinterpret_cast<volatile uint32_t *>(v.queues.va + QCOM_IRIS_QUEUE_BYTES + o));
    WUJI_LOG("video: queues at %#x, region %#x\n", v.queueIova, (uint32_t)qcom_iris_uc_region_size());
}
// iris_vpu4x_power_off_hardware
void powerOffHardware(void *)
{
    if (v.core.state == QcomIrisCoreInit && !v.booted) dump();
    if (!sm8850_video_cc_hardware_mode(&v.ccIo, &v.cc, false)) ccFailed("software mode");
    const int apv = qcom_iris_vpu4_power_off_apv(&v.vpuIo);
    sm8850_video_cc_apv_off(&v.ccIo, &v.cc);
    const int core = qcom_iris_vpu4_power_off_core(&v.vpuIo);
    sm8850_video_cc_hardware_off(&v.ccIo, &v.cc);
    if (apv || core) WUJI_LOG("video: power off: apv step %d, core step %d\n", apv, core);
}
void powerOffController(void *)
{
    const int ctrl = qcom_iris_vpu4_power_off_ctrl(&v.vpuIo);
    if (ctrl) WUJI_LOG("video: power off: controller step %d\n", ctrl);
    sm8850_video_cc_controller_off(&v.ccIo, &v.cc);
}

struct File {uint8_t *data; size_t size;};
int fileRead(void *context, uint64_t offset, void *to, size_t length)
{
    const File *f = static_cast<File *>(context);
    if (offset > f->size || length > f->size - offset) return 1;
    memcpy(to, f->data + offset, length);
    return 0;
}
// iris_load_fw_to_memory (qcom_mdt_load: metadata, memory setup, segments) and iris_fw_load (authentication, content protection).
// The carveout is written with aligned 32-bit stores through a device mapping, kept for the boot (WujiAudioPas.c's rules).
int loadFirmwareImage()
{
    if (native_gpu_addon_stage < 1) return -EAGAIN;
    File file = {};
    int rc = wuji_audio_file(kFwDir, kFwName, &file.data, &file.size);
    if (rc) return -rc;
    QcomMdtImage *image = IOMallocType(QcomMdtImage);
    IOBufferMemoryDescriptor *meta = nullptr;
    rc = qcom_mdt_parse(image, file.size, fileRead, &file) || qcom_mdt_span(image) > kCarveoutSize ? -EINVAL : 0;
    const uint64_t bytes = rc ? 0 : qcom_mdt_metadata_size(image);
    if (!rc) {
        meta = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, (IOOptionBits)kIODirectionInOut |
            (IOOptionBits)kIOMemoryPhysicallyContiguous, bytes, 0xfffffffffffff000ull);
        if (!meta || meta->prepare() != kIOReturnSuccess) rc = -ENOMEM;
    }
    if (!rc) {
        uint8_t *va = static_cast<uint8_t *>(meta->getBytesNoCopy());
        if (qcom_mdt_metadata(image, fileRead, &file, va, bytes)) rc = -EIO;
        else cleanToPoc(va, bytes);
    }
    if (!rc && !scm(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_INIT_IMAGE, 2, QCOM_IRIS_PAS_ID,
                    meta->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone), 0, 0, true))
        rc = -EIO;
    const bool initialized = !rc;
    if (!rc && image->relocatable && !scm(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_MEM_SETUP, 3, QCOM_IRIS_PAS_ID, kCarveout, qcom_mdt_span(image)))
        rc = -EIO;
    if (!rc && !v.carveout && !(v.carveout = ml_io_map(kCarveout, kCarveoutSize))) rc = -ENOMEM;
    for (unsigned i = 0; !rc && i < image->count; ++i) {
        const QcomMdtSegment &s = image->segment[i];
        uint64_t at = 0;
        if (!s.load) continue;
        if (qcom_mdt_place(image, i, kCarveout, kCarveoutSize, &at) || (at & 3) || s.file_offset + s.file_size > file.size) {rc = -EINVAL; break;}
        volatile uint32_t *to = reinterpret_cast<volatile uint32_t *>(v.carveout + at);
        const uint64_t end = (s.memory_size + 3) & ~UINT64_C(3);
        for (uint64_t o = 0; o < end; o += 4) {
            uint32_t word = 0;
            if (o < s.file_size) memcpy(&word, file.data + s.file_offset + o, s.file_size - o < 4 ? (size_t)(s.file_size - o) : 4);
            to[o / 4] = word;
        }
    }
    barrier();
    if (!rc && !scm(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_AUTH_AND_RESET, 1, QCOM_IRIS_PAS_ID)) rc = -EIO;
    // Content protection, the iris 4 form: one call for each region, its kind first (1: secure non-pixel, 5: non-secure) and its range,
    // as the tablet's driver makes them. The one-call form of the generations before (0, 0x25800000, 0x01000000, 0x24800000) is accepted
    // too, but leaves the core fetching its firmware through the non-secure stream.
    if (!rc && (!scm(kSvcMp, kMpVideoVar, 4, 1, 0, 0x01000000, 0x24800000) || !scm(kSvcMp, kMpVideoVar, 4, 5, 0, 0x25800000, 0xda400000)))
        rc = -EIO;
    // Android makes this call between every power-on of the iris 4 and its boot, the first included (smc trace of
    // 2026-12-18).
    if (!rc && !scm(kSvcBoot, kBootSetRemoteState, 2, 1, 0)) rc = -EIO;
    if (rc && initialized) scm(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_SHUTDOWN, 1, QCOM_IRIS_PAS_ID);
    if (meta) {meta->complete(); meta->release();}
    IOFreeType(image, QcomMdtImage);
    wuji_audio_file_free(file.data, file.size);
    WUJI_LOG("video: firmware load -> %d\n", rc);
    return rc;
}
// With the lock held throughout, as iris_core_init holds core->lock: no session sees an initializing core half loaded.
int loadFirmware(void *)
{
    const int rc = loadFirmwareImage();
    native_video_stats[10] = rc;
    return rc;
}
void unloadFirmware(void *) {scm(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_SHUTDOWN, 1, QCOM_IRIS_PAS_ID);}
int setRemoteState(void *, bool resume) {return scm(kSvcBoot, kBootSetRemoteState, 2, resume ? 1 : 0) ? 0 : -EIO;}

// The line's disable depth, as enable_irq / disable_irq count it: masked while it is above zero.
void irqDepth(int change)
{
    const IOInterruptState state = IOSimpleLockLockDisableInterrupt(v.irqLock);
    const unsigned before = v.irqDepth;
    v.irqDepth = change > 0 ? before + 1 : before ? before - 1 : 0;
    if (!before && v.irqDepth) armcpu_spi_mask(kIntid, true);
    else if (before && !v.irqDepth) armcpu_spi_mask(kIntid, false);
    IOSimpleLockUnlockEnableInterrupt(v.irqLock, state);
}
void enableIrq(void *) {irqDepth(-1);}
void disableIrq(void *) {irqDepth(1);}
// iris_hfi_isr: disable_irq_nosync, then the thread
void primary(void *)
{
    irqDepth(1);
    native_video_stats[3] = native_video_stats[3] + 1;
    __atomic_store_n(&v.irqPending, 1u, __ATOMIC_RELEASE);
    thread_wakeup((event_t)&v.irqPending);
}
bool waitInit(void *, unsigned ms)
{
    uint64_t deadline;
    clock_interval_to_deadline(ms, kMillisecondScale, &deadline);
    while (!v.initSignalled && mach_absolute_time() < deadline) IOLockSleepDeadline(v.lock, &v.initSignalled, deadline, THREAD_UNINT);
    const bool signalled = v.initSignalled;
    v.initSignalled = false;
    return signalled;
}
void signalInit(void *) {v.initSignalled = true; IOLockWakeup(v.lock, &v.initSignalled, false);}
void scheduleWork(uint64_t *slot, unsigned ms)
{
    *slot = nowMs() + ms;
    if (!*slot) *slot = 1;
    __atomic_store_n(&v.workPending, 1u, __ATOMIC_RELEASE);
    thread_wakeup((event_t)&v.workPending);
}
void scheduleRecovery(void *, unsigned ms) {scheduleWork(&v.recoveryAt, ms);}
void scheduleSuspend(void *, unsigned ms) {scheduleWork(&v.suspendAt, videoMode & 16 ? 10 : ms);}   // bit 4: a power cycle test
uint64_t nowOp(void *) {return nowMs();}
void dump();
void logText(void *, const char *text)
{
    static unsigned dumps;
    if (!strncmp(text, "iris: system error", 18) && dumps++ < 2) dump();   // before the recovery powers the core off
    if (!strncmp(text, "video-firmware", 14) || !strncmp(text, "vfw", 3)) {strlcpy(native_video_text, text, sizeof native_video_text); WUJI_LOG("video: firmware %s\n", text);}
    else {
        const uint32_t n = native_video_fw_lines;
        strlcpy(native_video_fw_text[n & 3], text, sizeof native_video_fw_text[0]);
        native_video_fw_lines = n + 1;
        if (!strncmp(text, "<VFW_E", 6) && !strnstr(text, "ParseC2SysPacket", 120)) {   /* not its version and licence lines */
            const uint32_t e = native_video_fw_errors;
            strlcpy(native_video_fw_error[e < 2 ? e : 2 + (e & 3)], text, sizeof native_video_fw_error[0]);
            native_video_fw_errors = e + 1;
        }
        WUJI_LOG("video: %s\n", text);
    }
}
const struct qcom_iris_core_ops kOps = {nullptr, powerOnController, powerOnHardware, setHwmode, powerOffHardware, powerOffController,
    loadFirmware, unloadFirmware, setRemoteState, enableIrq, disableIrq, waitInit, signalInit, scheduleRecovery, scheduleSuspend, nowOp,
    logText};

void note()
{
    native_video_stats[5] = (int32_t)v.core.state;
    native_video_stats[6] = (int32_t)v.core.last_error;
    native_video_stats[7] = (int32_t)v.core.recoveries;
    native_video_stats[15] = (int32_t)v.mmu.last_status;
    native_video_stats[16] = (int32_t)(v.mmu.iova.allocated / 4096);
}

// iris_hfi_isr_handler
void irqThread(void *, wait_result_t)
{
    thread_set_thread_name(current_thread(), "wuji-video-irq");
    for (;;) {
        assert_wait((event_t)&v.irqPending, THREAD_UNINT);
        if (__atomic_exchange_n(&v.irqPending, 0u, __ATOMIC_ACQ_REL)) clear_wait(current_thread(), THREAD_AWAKENED);
        else {thread_block(THREAD_CONTINUE_NULL); __atomic_store_n(&v.irqPending, 0u, __ATOMIC_RELEASE);}
        IOLockLock(v.lock);
        const bool enable = qcom_iris_core_thread(&v.core);
        native_video_stats[4] = native_video_stats[4] + 1;
        note();
        IOLockUnlock(v.lock);
        if (enable) irqDepth(-1);
    }
}
// the deferred work: autosuspend (pm_runtime) and the system error handler
void workThread(void *, wait_result_t)
{
    thread_set_thread_name(current_thread(), "wuji-video-work");
    for (;;) {
        IOLockLock(v.lock);
        const uint64_t now = nowMs();
        if (v.recoveryAt && now >= v.recoveryAt) {
            v.recoveryAt = 0;
            qcom_iris_core_recover(&v.core);
        }
        if (v.suspendAt && nowMs() >= v.suspendAt) {
            v.suspendAt = 0;
            const bool was = v.core.suspended;
            if ((videoMode & 16) && !v.core.usage) v.core.last_busy_ms = nowMs() - 10000;
            qcom_iris_core_autosuspend(&v.core);
            if (!was && v.core.suspended) {
                native_video_stats[8] = native_video_stats[8] + 1;
                if ((videoMode & 16) && native_video_stats[8] % 50 == 0) WUJI_LOG("video: %d power-offs\n", native_video_stats[8]);
            }
        }
        note();
        uint64_t next = UINT64_MAX;
        if (v.recoveryAt && v.recoveryAt < next) next = v.recoveryAt;
        if (v.suspendAt && v.suspendAt < next) next = v.suspendAt;
        IOLockUnlock(v.lock);
        if (next == UINT64_MAX) assert_wait((event_t)&v.workPending, THREAD_UNINT);
        else {
            const uint64_t t = nowMs();
            uint64_t deadline;
            clock_interval_to_deadline(next > t ? (uint32_t)(next - t) : 0, kMillisecondScale, &deadline);
            assert_wait_deadline((event_t)&v.workPending, THREAD_UNINT, deadline);
        }
        if (__atomic_exchange_n(&v.workPending, 0u, __ATOMIC_ACQ_REL)) clear_wait(current_thread(), THREAD_AWAKENED);
        else {thread_block(THREAD_CONTINUE_NULL); __atomic_store_n(&v.workPending, 0u, __ATOMIC_RELEASE);}
    }
}

// ---- memory for the VPU ----
void *hostAllocate(void *, size_t bytes) {return IOMallocData(bytes);}
void hostRelease(void *, void *memory, size_t bytes) {IOFreeData(memory, bytes);}

int mapPrepared(IOMemoryDescriptor *memory, uint64_t first, uint64_t end, uint32_t align, uint32_t *iova)
{
    size_t count = 0;
    for (uint64_t at = first; at < end;) {
        IOByteCount length = 0;
        const addr64_t pa = memory->getPhysicalSegment(at, &length, kIOMemoryMapperNone);
        if (!pa || (pa & 4095) || !length) return -EFAULT;
        if (pa + length > (UINT64_C(1) << v.mmu.arena.config.output_bits)) return -EFAULT;   /* past what the VPU's table reaches */
        at += length > end - at ? end - at : length;
        ++count;
    }
    struct qcom_iris_segment *segments = IONewData(struct qcom_iris_segment, count);
    if (!segments) return -ENOMEM;
    size_t n = 0;
    for (uint64_t at = first; at < end; ++n) {
        IOByteCount length = 0;
        const addr64_t pa = memory->getPhysicalSegment(at, &length, kIOMemoryMapperNone);
        const uint64_t take = length > end - at ? end - at : length;
        segments[n] = {pa, (take + 4095) & ~UINT64_C(4095)};
        at += take;
    }
    const int rc = qcom_iris_mmu_map(&v.mmu, segments, count, align, iova);
    IODeleteData(segments, struct qcom_iris_segment, count);
    return rc;
}
}  // namespace

bool QcomIrisDeviceReady(void) {return __atomic_load_n(&v.ready, __ATOMIC_ACQUIRE);}
IOLock *QcomIrisDeviceLock(void) {return v.lock;}
struct qcom_iris_core *QcomIrisDeviceCore(void) {return QcomIrisDeviceReady() ? &v.core : nullptr;}

int QcomIrisDeviceAllocate(uint64_t bytes, QcomIrisBuffer *b)
{
    *b = {};
    bytes = (bytes + 4095) & ~UINT64_C(4095);
    const uint64_t limit = UINT64_C(1) << v.mmu.arena.config.output_bits;
    /* A physical mask makes the kernel allocate the buffer as one contiguous run, which a 4K stream's buffers (50 to 130 MB each)
     * did not get (run123: the capture start failed with ENOMEM). The VPU's table reaches at least 64 GiB of physical addresses on
     * this SoC, above all of its memory, so the buffer needs no mask and may lie in scattered pages; a smaller reach keeps it. */
    /* Pageable memory that prepare() wires: wiring waits for pages and reclaims the file cache for them, where a wired kernel
     * allocation is refused at once when the free list is short. The system runs with tens of MiB free, and a 16.8 MiB reference
     * picture was refused that way (run125: "[video alloc] refused 3 pages 4106 step 1"). The GPU's buffers are made the same way. */
    IOBufferMemoryDescriptor *memory = limit >= (UINT64_C(1) << 36)
        ? IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, (IOOptionBits)kIODirectionInOut | (IOOptionBits)kIOMemoryPageable, bytes, 4096)
        : IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, (IOOptionBits)kIODirectionInOut, bytes, (limit - 1) & ~UINT64_C(4095));
    const auto refused = [&](int step, int result) {
        native_video_alloc[0] = native_video_alloc[0] + 1; native_video_alloc[1] = (int32_t)(bytes >> 12);
        native_video_alloc[2] = step; native_video_alloc[3] = result; native_video_alloc[4] = (int32_t)v.mmu.arena.config.output_bits;
    };
    if (!memory) {refused(1, 0); return -ENOMEM;}
    if (const IOReturn wired = memory->prepare(); wired != kIOReturnSuccess) {refused(2, (int)wired); memory->release(); return -ENOMEM;}
    bzero(memory->getBytesNoCopy(), (size_t)bytes);
    uint32_t iova = 0;
    const int rc = mapPrepared(memory, 0, bytes, 4096, &iova);
    if (rc) {refused(3, rc); memory->complete(); memory->release(); return rc;}
    *b = {memory, iova, 0, bytes, memory->getBytesNoCopy(), nullptr};
    native_video_stats[17] = native_video_stats[17] + 1;
    return 0;
}

int QcomIrisDeviceMap(IOMemoryDescriptor *memory, uint64_t offset, uint64_t length, QcomIrisBuffer *b)
{
    *b = {};
    if (!memory || !length || offset + length > memory->getLength() || offset + length < offset) return -EINVAL;
    const uint64_t first = offset & ~UINT64_C(4095), end = (offset + length + 4095) & ~UINT64_C(4095);
    if (memory->prepare(kIODirectionInOut) != kIOReturnSuccess) return -ENOMEM;
    memory->retain();
    uint32_t iova = 0;
    const int rc = mapPrepared(memory, first, end > memory->getLength() ? memory->getLength() : end, 4096, &iova);
    if (rc) {memory->complete(kIODirectionInOut); memory->release(); return rc;}
    *b = {memory, iova, first, end - first, nullptr, nullptr};
    native_video_stats[17] = native_video_stats[17] + 1;
    return 0;
}

void QcomIrisDeviceRelease(QcomIrisBuffer *b)
{
    if (!b->memory) return;
    // A buffer whose translation could not be removed stays wired and referenced: the VPU may still reach it.
    if (qcom_iris_mmu_unmap(&v.mmu, b->iova, (b->bytes + 4095) & ~UINT64_C(4095))) {*b = {}; return;}
    b->memory->complete(kIODirectionInOut);
    b->memory->release();
    native_video_stats[17] = native_video_stats[17] - 1;
    *b = {};
}

int QcomIrisDeviceSend(const void *message, uint32_t size) {return qcom_iris_core_send(&v.core, message, size);}
bool QcomIrisDeviceWait(struct qcom_iris_session *s, unsigned ms)
{
    uint64_t deadline;
    clock_interval_to_deadline(ms, kMillisecondScale, &deadline);
    while (!s->responded && s->state != QcomIrisError && mach_absolute_time() < deadline)
        IOLockSleepDeadline(v.lock, s, deadline, THREAD_UNINT);
    return s->responded;
}
void QcomIrisDeviceSignal(struct qcom_iris_session *s) {IOLockWakeup(v.lock, s, false);}
int QcomIrisDeviceAllocateInternal(uint32_t bytes, uint64_t *device_addr, void **handle)
{
    QcomIrisBuffer *b = IOMallocType(QcomIrisBuffer);
    const int rc = QcomIrisDeviceAllocate(bytes, b);
    if (rc) {IOFreeType(b, QcomIrisBuffer); return rc;}
    *device_addr = b->iova;
    *handle = b;
    return 0;
}
void QcomIrisDeviceReleaseInternal(void *handle)
{
    auto *b = static_cast<QcomIrisBuffer *>(handle);
    if (!b) return;
    QcomIrisDeviceRelease(b);
    IOFreeType(b, QcomIrisBuffer);
}

namespace {
// The context bank, ASID and stream slots, under the apps SMMU lock: Sm8550AppsSmmu.c's pick, the bank scanned from the top as
// WujiWifi.c does (the firmware's own banks are the low ones).
int pickDomain(uint32_t &id2, uint32_t &pages)
{
    const uint32_t id0 = rd(v.smmu, 0x20), id1 = rd(v.smmu, 0x24), scr0 = rd(v.smmu, 0);
    id2 = rd(v.smmu, 0x28);
    const unsigned slots = id0 & 255, banks = id1 & 255, s2banks = (id1 >> 16) & 255;
    pages = 1u << (((id1 >> 28) & 7) + 1);
    if (!(id0 & 1u << 30) || !(id0 & 1u << 27) || (id0 & 1u << 8) || !(id2 & 1u << 12) || !slots || slots > 128 || banks < 2 || banks > 128 ||
        s2banks >= banks || (id1 >> 31) || (pages + banks) * 4096u > kSmmuSize || (scr0 & 1))
        return -ENOTSUP;
    bool used[128] = {};
    unsigned found = 0;
    for (unsigned i = 0; i < slots; ++i) {
        const uint32_t smr = rd(v.smmu, 0x800 + i * 4), s2cr = rd(v.smmu, 0xc00 + i * 4);
        if (((s2cr >> 16) & 3) == 0 && (s2cr & 255) < banks && (smr & 0x80000000u)) used[s2cr & 255] = true;
        if (!(smr & 0x80000000u)) {if (found < kStreams) v.slots[found++] = i; continue;}
        for (const uint16_t sid : kSids)
            if (!((smr ^ sid) & 0x7fff & ~((smr >> 16) & 0x7fff))) {
                WUJI_LOG("video: stream %#x already in slot %u: %#x -> %#x\n", sid, i, smr, s2cr);
                return -EBUSY;
            }
    }
    if (found < kStreams) return -ENOSPC;
    v.bank = banks;
    for (unsigned i = banks - 1; i-- > (s2banks ? s2banks : 1);)
        if (!used[i] && !(rd(v.smmu, (pages + i) * 4096) & 1)) {v.bank = i; break;}
    if (v.bank == banks) return -ENOSPC;
    for (unsigned candidate = 1; candidate < 256; ++candidate) {
        bool taken = false;
        for (unsigned i = s2banks; i < banks && !taken; ++i)
            taken = i != v.bank && (rd(v.smmu, (pages + i) * 4096) & 1) && rd(v.smmu, (pages + i) * 4096 + 0x24) >> 16 == candidate;
        if (!taken) {v.asid = candidate; return 0;}
    }
    return -ENOSPC;
}
int routeStreams()
{
    for (unsigned k = 0; k < kStreams; ++k) {
        const uint32_t smr = 0x80000000u | kSids[k];
        wr(v.smmu, 0xc00 + v.slots[k] * 4, v.bank);
        wr(v.smmu, 0x800 + v.slots[k] * 4, smr);
        if ((rd(v.smmu, 0xc00 + v.slots[k] * 4) & 0x300ff) == v.bank && rd(v.smmu, 0x800 + v.slots[k] * 4) == smr) continue;
        for (unsigned u = 0; u <= k; ++u) {wr(v.smmu, 0x800 + v.slots[u] * 4, 0); wr(v.smmu, 0xc00 + v.slots[u] * 4, 2u << 16);}
        return -EIO;
    }
    return 0;
}
// iris_probe without the video devices: the registers, the domain, the queues, the interrupt and the threads; the core powers on
// at the first session (iris_core_init).
bool start()
{
    if (!mapWindow(v.vpu, kVpu, QCOM_IRIS_SIZE) || !mapWindow(v.gcc, SM8850_GCC_BASE, SM8850_GCC_VIDEO_SIZE) ||
        !mapWindow(v.videocc, SM8850_VIDEO_CC_BASE, SM8850_VIDEO_CC_SIZE) || !mapWindow(v.smmu, kSmmu, kSmmuSize))
        {fail(StMapped, -ENOMEM); return false;}
    if (!iris_media_prepare()) {fail(StMapped, -ENOMEM); return false;}
    v.lock = IOLockAlloc();
    v.irqLock = IOSimpleLockAlloc();
    if (!v.lock || !v.irqLock) {fail(StMapped, -ENOMEM); return false;}
    v.vpuIo = {nullptr, vpuRead, vpuWrite, delayUs};
    v.ccIo = {nullptr, ccRead, ccWrite, delayUs};
    native_video_stats[0] = StMapped;
    {
        AppsSmmuLock guard;
        if (!guard.ready()) {fail(StDomain, -EBUSY); return false;}
        uint32_t id2 = 0, pages = 0;
        int rc = pickDomain(id2, pages);
        static const uint8_t oas[6] = {32, 36, 40, 42, 44, 48};
        const unsigned code = (id2 >> 4) & 15, output = code < 6 ? oas[code] : 0;
        if (!rc && !output) rc = -ENOTSUP;
        if (!rc) {
            v.tables.limit = UINT64_C(1) << output;
            v.tables.provider = {&v.tables, TablePages::allocate, TablePages::find, TablePages::overlaps};
            const struct qcom_iris_mmu_memory memory = {nullptr, hostAllocate, hostRelease};
            const ArmSmmu4KLiveVisibility visibility = {nullptr, publishTable};
            rc = qcom_iris_mmu_prepare(&v.mmu, &memory, &v.tables.provider, &visibility, output);
            const ArmSmmu4KIo kit = {nullptr, (size_t)kSmmuSize, kitRead32, kitRead64, kitWrite32, kitWrite64, kitBarrier};
            if (!rc) rc = qcom_iris_mmu_program(&v.mmu, &kit, v.bank, v.asid, kPollBudget);
            if (!rc) rc = routeStreams();
        }
        native_video_stats[2] = (int32_t)(v.bank | v.asid << 8 | output << 24);
        native_video_stats[15] = (int32_t)v.mmu.last_status;
        WUJI_LOG("video: SMMU bank %u asid %u output %u slots %u %u %u %u -> %d (table status %d)\n", v.bank, v.asid, output, v.slots[0],
                 v.slots[1], v.slots[2], v.slots[3], rc, (int)v.mmu.last_status);
        if (rc) {fail(StDomain, rc); return false;}
    }
    native_video_stats[0] = StDomain;

    // The UC region: the queue table and queues, then the SFR, in one region of the size the firmware is told (1 MiB aligned).
    const uint32_t region = qcom_iris_uc_region_size();
    const struct qcom_iris_segment segment = {kQueuePa, region};
    int rc = mapWindow(v.queues, kQueuePa, region) ? qcom_iris_mmu_map(&v.mmu, &segment, 1, 1u << 20, &v.queueIova) : -ENOMEM;
    if (rc) {fail(StQueues, rc); return false;}
    for (uint32_t o = 0; o < region; o += 4) *reinterpret_cast<volatile uint32_t *>(v.queues.va + o) = 0;
    const struct qcom_iris_queues queues = {v.queues.va, v.queueIova};
    qcom_iris_core_setup(&v.core, &kOps, &v.vpuIo, &queues, reinterpret_cast<volatile uint32_t *>(v.queues.va + QCOM_IRIS_QUEUE_BYTES),
                         v.queueIova + (uint32_t)QCOM_IRIS_QUEUE_BYTES, kPipes);
    {   /* log-video=1: the firmware writes its error, fatal and high messages to the debug queue ([video fw] rows). */
        uint32_t logging = 0;
        if (PE_parse_boot_argn("log-video", &logging, sizeof logging) && logging) v.core.debug_level = 1 | 2 | 8;
    }
    native_video_stats[0] = StQueues;

    // Requested disabled, as the line stays until the first power-on enables it.
    v.irqDepth = 1;
    if (armcpu_spi_attach(kIntid, false, primary, nullptr, nullptr, nullptr)) {fail(StInterrupt, -EIO); return false;}
    armcpu_spi_mask(kIntid, true);
    native_video_stats[0] = StInterrupt;

    thread_t thread = nullptr;
    if (kernel_thread_start(irqThread, nullptr, &thread) != KERN_SUCCESS) {fail(StThreads, -ENOMEM); return false;}
    thread_deallocate(thread);
    if (kernel_thread_start(workThread, nullptr, &thread) != KERN_SUCCESS) {fail(StThreads, -ENOMEM); return false;}
    thread_deallocate(thread);
    __atomic_store_n(&v.ready, true, __ATOMIC_RELEASE);
    native_video_stats[0] = StReady;
    return true;
}
// wuji-video=2: one core start, as the first session does it, then the autosuspend 1.5 s later.
void selfTest()
{
    IOLockLock(v.lock);
    int rc = qcom_iris_core_get(&v.core);
    if (!rc) {rc = qcom_iris_core_init(&v.core); qcom_iris_core_put(&v.core);}
    note();
    IOLockUnlock(v.lock);
    WUJI_LOG("video: core start -> %d: state %d, interrupts %d, last error %#x\n", rc, (int)v.core.state, native_video_stats[3],
             v.core.last_error);
    IOSleep(4000);
    WUJI_LOG("video: 4 s later: suspended %d (%d suspends), state %d\n", v.core.suspended, native_video_stats[8], (int)v.core.state);
    IOLockLock(v.lock);
    rc = qcom_iris_core_get(&v.core);
    if (!rc) qcom_iris_core_put(&v.core);
    IOLockUnlock(v.lock);
    WUJI_LOG("video: resume -> %d\n", rc);
}
// wuji-video bit 2: power cycles of the core, one after the other, each with a firmware boot.
void stressThread(void *, wait_result_t)
{
    while (nowMs() < 85000) IOSleep(1000);
    unsigned good = 0, bad = 0, busy = 0;
    for (unsigned n = 1; n <= 1500; ++n) {
        IOLockLock(v.lock);
        int rc = qcom_iris_core_get(&v.core);
        if (!rc) {if (n == 1) rc = qcom_iris_core_init(&v.core); qcom_iris_core_put(&v.core);}
        rc ? ++bad : ++good;
        IOLockUnlock(v.lock);
        IOSleep(n % 5);
        IOLockLock(v.lock);
        v.core.last_busy_ms = nowMs() - 10000;
        qcom_iris_core_autosuspend(&v.core);
        if (!v.core.suspended) ++busy;
        IOLockUnlock(v.lock);
        IOSleep(n % 7 * 5);
        if (n % 100 == 0 || n == 1) WUJI_LOG("video: stress %u: %u good, %u bad, %u stayed up\n", n, good, bad, busy);
    }
    thread_terminate(current_thread());
}
}  // namespace

extern "C" int vt_paravirt_attach(void);   // drivers/QcomIris/kernel/VtParavirt.cpp: vt-paravirt=0 leaves VideoToolbox its own codecs
extern "C" void wuji_video_start(void)
{
    unsigned mode = 0;
    PE_parse_boot_argn("wuji-video", &mode, sizeof mode);
    if (!mode) return;
    videoMode = mode;
    const bool up = start();
    WUJI_LOG("video: platform stage %d error %d\n", native_video_stats[0], native_video_stats[1]);
    if (!up) return;
    if (mode == 2) selfTest();
    thread_t thread;
    if ((mode & 4) && kernel_thread_start(stressThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    WUJI_LOG("video: VideoToolbox service -> %d\n", vt_paravirt_attach());
}
