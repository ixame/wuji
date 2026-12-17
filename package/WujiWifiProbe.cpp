// SPDX-License-Identifier: BSD-2-Clause-Patent
// Wi-Fi on wuji (Lenovo TB324ZC, SM8850, WCN7860 "Peach v2" 17cb:110e on PCIe0), the official way (UniXNU docs/zh/porting/network.md,
// docs/zh/drivers/ath12k-wifi.md): the board provides struct lx_platform and struct nw_board (Ath12kWifi include/nw_abi.h) and runs the
// reusable Ath12kWifi stack (Linux ath12k + mac80211 + cfg80211), which does the chip power-up, MHI and the firmware boot, QRTR/QMI and the
// driver start itself. This file is UniXNU-sheng package/WifiProbe.cpp (same iPadOS 27.0.1 24A446) taken line by line for everything
// above the hardware: the platform callbacks, the DMA arena allocator, the log rings and RAM dump reader, the firmware cache, the MAC
// publication, configuration space, the DesignWare iMSI receiver on PCIe0's msi0 line, the control endpoint and the worker loop, with
// sheng's names. What differs, and why:
//  - The hardware comes from WujiWifi.c (GPL-2.0-only, pudding-derived) through WujiWifi.h, instead of sheng's own SM8550 bring-up and
//    ShengUfs's native_ufs_extra_* window: power, the PCIe0 link, BAR0 and the endpoint (milestone 1, apfs-107 PASS) and an own apps
//    SMMU context bank for SID 0x1401 (apfs-110 PASS), now over a wired non-cacheable arena of sheng's size (96 MiB, wifi-dma-mib)
//    at IOVA 0x20000000 (inside the Android cnss window [0x18000000, 0xb0000000), pista: Peach firmware fails high in 32 bits).
//    One mapper and one fault latch: every address used here is one WujiWifi.c mapped and checked.
//  - Bus mastering goes on only after the own context is attached (sheng sets it earlier, its stream was set at UFS init).
//  - The iMSI registers are in wuji's DBI (dm_core 0x4_0000_0000, WujiWifi.c W_DBI) instead of sheng's 0x60000000. msi0 is SPI 141
//    on SM8850 as on SM8550: kaanapali.dtsi (refs/xlie-linux arch/arm64/boot/dts/qcom/kaanapali.dtsi:2384, the official SoC tree; the
//    same in torvalds master) lists msi0..msi7 = SPI 141..148 and global = SPI 140; wuji's Android DT (captures/wuji-gpu/wuji.dts
//    pcie@1c00000) has the same global 0x8c = 140 and INTx 0x95..0x98 = 149..152 but routes MSIs to the GIC ITS, which ArmCpu does
//    not drive. Delivery through Gunyah is unproven on wuji (no MSI on apfs-114/117/119/120), so the stack is polled until a first MSI
//    arrives (docs network.md step 6: confirm the interrupt, then rely on it; msiTrusted). With none in the first 10 s after the attach
//    the receiver goes off, logging once what the receiver and the MSI page saw; polling just goes on.
//  - Firmware: Android's Peach v2 files under /private/var/ngpu/firmware/qcom/peach (WifiFirmware.h), with the ath12k names mapped
//    onto them (fwAlias). wlan_mac.bin is sheng's generated address (unique-chip-id), the one publishMac puts in the device tree
//    from the late probe (wuji_wifi_publish_mac, before launchd), so MobileGestalt, wifid and the firmware agree.
//  - Health: Ath12kWifi reads and writes BAR0 directly, past WujiWifi.c's gate. The poll runs the board's health check every 100 ms
//    (own context fault-free, link up, BAR0/command restored after an endpoint core reset as sheng linkRecover); a failure stops the
//    worker before its next register access (wuji's rule: no BAR access after a fault; a dead link otherwise ends in an SError).
//  - Only the boot argument wuji-f gates it (the command line is full): 0x2 survey + link as before, 0x20000 the stack.
//  - sheng's SM8550 bring-up (PMIC, RPMh rails, MhiBoot stages 3/4, chipPowerUp at window 0x310c) is not here: WujiWifi.c powers the
//    chip, and Ath12kWifi does the chip-side power-up with the window register of the chip definition.
//  - The rings (native_wifi_text/_note) are heap blocks reached through pointers of the same names, and strings sit in __DATA_CONST:
//    the native __DATA and __TEXT have no room (BootLog.c/BootDiagExport.c read the pointers).
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <kern/thread.h>
#include <kern/cpu_data.h>
#include <pexpert/pexpert.h>
#include <string.h>
#include "nw_abi.h"
#include "WifiFirmware.h"
#include "nw_control_endpoint.h"
#include <sys/kern_control.h>
#include <sys/kern_control_private.h>
#include <sys/kpi_mbuf.h>
#include <sys/errno.h>
#include <libkern/c++/OSData.h>
#include <libkern/OSKextLib.h>
#include <mach/kmod.h>
#include <stdarg.h>
#include <kern/task.h>
#include <stdint.h>
#include "WujiWifi.h"
#include "WujiLog.h"

// A string kept in __DATA_CONST, as WUJI_LOG keeps its formats (the native __TEXT hole is nearly full). WUJI_WIFI_FORMAT_CHECK builds
// the file with plain literals and printf checking instead (a compile-only check).
#ifdef WUJI_WIFI_FORMAT_CHECK
#define K(s) s
#define WIFI_PRINTF __attribute__((format(printf, 2, 3)))
#else
#define K(s) ({static const char k_[] __attribute__((section("__DATA_CONST,__const"))) = s; k_;})
#define WIFI_PRINTF
#endif

extern "C" void native_wifi_logf(int level, const char *fmt, ...) WIFI_PRINTF;
extern "C" int armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *) __attribute__((weak_import));
extern "C" volatile int32_t wuji_touch_stats[8];   // TouchProbe.cpp: [0] 1..3 while its thread runs, 4 or <0 when done
// [0] stage: 1 thread started, 2 Data firmware found, 16 link up (milestone 1), 17 endpoint ready, 18 DMA arena attached, 19 bus master
// on; negative: the stage that failed. [1] the error. [15] the endpoint's vendor/device word.
extern "C" {volatile uint32_t native_wifi_stats[29];
// The stack: [0] 20 platform set, 21 started, 0x8000xxxx start failed (-errno), negative: -11 no arena, -12 no capabilities, -2 no
// firmware, -30 stopped by the board's health check; [1] stage | scans << 8 | networks << 16.
volatile uint32_t native_wifi_mhi[16];
volatile uint32_t native_wifi_mhi_ms[8];
// The WiFi module's messages: a ring of 512 lines, newest at native_wifi_text_n - 1 (heap, see above).
char (*native_wifi_text)[112]; volatile uint32_t native_wifi_text_n;
// The same messages of level 6 and below (notices, warnings, errors) in a ring of their own, which the driver's debug lines do not push out.
char (*native_wifi_note)[112]; volatile uint32_t native_wifi_note_n;}

extern kmod_info_t g_kernel_kmod_info;
// WifiNet.cpp (sheng, verbatim): weak, so the board links before the network side is in the build.
extern "C" void native_wifi_net_static_init(void) __asm__("__GLOBAL__sub_I_WifiNet.cpp") __attribute__((weak_import));
extern "C" void sheng_wifi_net_start(const uint8_t mac[6]) __attribute__((weak_import));
namespace {
constexpr unsigned kTextLines = 512, kNoteLines = 128, kLine = 112;
constexpr uint32_t kPortDebug0 = 0x728;
volatile uint32_t *gCfg, *gDbi, *gParf;   // the endpoint's configuration window and the root port's DBI (WujiWifi.c's mappings)

// ---- Stage 6 (sheng): the WiFi module (Ath12kWifi) on this board. It does its own chip power-up, MHI boot, QRTR/QMI and driver start; the
// board provides register access, configuration space, DMA memory from the endpoint's SMMU window, Data firmware files, a clock and a log.
// The block table is allocated once, at the first start (a static table would sit in the kernel's __DATA).
constexpr unsigned kArenaBlocks = 32768;
struct Arena {uint8_t *va; uint64_t iova; size_t bytes; struct Block {uint32_t off, size; bool used;} *blocks; unsigned count; size_t used, peak; unsigned failures;} gArena;
bool arenaInit(const wuji_wifi_arena &a) {
    if (!a.va || !a.bytes) return false;
    if (!gArena.blocks) gArena.blocks = static_cast<Arena::Block *>(IOMallocData(kArenaBlocks * sizeof(Arena::Block)));
    if (!gArena.blocks) return false;
    gArena.va = a.va; gArena.iova = a.iova; gArena.bytes = a.bytes;
    gArena.blocks[0] = {4096, (uint32_t)(gArena.bytes - 4096), false}; gArena.count = 1;   // the first page is the interrupt sink
    gArena.used = gArena.peak = 4096; gArena.failures = 0;
    bzero(gArena.va, gArena.bytes);
    return true;
}
// Buffers the endpoint reads or writes sit at addresses aligned to their size rounded up to a power of two, with no upper limit: the boot loader
// refuses an image address that is only page aligned, before it makes any transfer (the registers that name the address and size of a failed transfer
// stay zero), the firmware's host memory regions (several MiB) go through the same address translation, and an IOMMU-backed DMA allocator hands out
// addresses aligned that way.
void pLog(int level, const char *line);
void *arenaAlloc(size_t n, uint64_t *bus) {
    n = (n + 63) & ~(size_t)63;
    if (n >= 4096) n = (n + 4095) & ~(size_t)4095;
    uint32_t align = 64;
    if (n >= 4096) {align = 4096; while (align < n) align <<= 1;}
    for (unsigned i = 0; i < gArena.count; ++i) {
        Arena::Block &b = gArena.blocks[i];
        if (b.used) continue;
        const uint32_t start = (b.off + align - 1) & ~(align - 1), pad = start - b.off;
        if (b.size < pad + n) continue;
        const bool tail = b.size > pad + n;
        if (gArena.count + (pad ? 1 : 0) + (tail ? 1 : 0) > kArenaBlocks) continue;
        const unsigned extra = (pad ? 1u : 0u) + (tail ? 1u : 0u);
        const Arena::Block whole = b;
        memmove(&gArena.blocks[i + extra], &gArena.blocks[i], (gArena.count - i) * sizeof(Arena::Block));
        gArena.count += extra;
        unsigned at = i;
        if (pad) {gArena.blocks[at] = {whole.off, pad, false}; ++at;}
        gArena.blocks[at] = {start, (uint32_t)n, true};
        if (tail) gArena.blocks[at + 1] = {start + (uint32_t)n, whole.size - pad - (uint32_t)n, false};
        uint8_t *p = gArena.va + start;
        gArena.used += n; if (gArena.used > gArena.peak) gArena.peak = gArena.used;
        bzero(p, n);
        if (bus) *bus = gArena.iova + start;
        return p;
    }
    ++gArena.failures;
    uint32_t freeTotal = 0, freeMax = 0;
    for (unsigned i = 0; i < gArena.count; ++i) if (!gArena.blocks[i].used) {freeTotal += gArena.blocks[i].size; if (gArena.blocks[i].size > freeMax) freeMax = gArena.blocks[i].size;}
    char line[96];
    snprintf(line, sizeof line, K("dma window full: want %zu free %u largest %u blocks %u"), n, freeTotal, freeMax, gArena.count);
    pLog(3, line);
    // used blocks by size class: up to 4 KiB, 64 KiB, 512 KiB, larger (count and KiB)
    uint32_t cnt[4] = {0, 0, 0, 0}, kib[4] = {0, 0, 0, 0}, big[4] = {0, 0, 0, 0};
    for (unsigned i = 0; i < gArena.count; ++i) if (gArena.blocks[i].used) {
        const uint32_t sz = gArena.blocks[i].size;
        const unsigned c = sz <= 4096 ? 0 : sz <= 65536 ? 1 : sz <= 524288 ? 2 : 3;
        ++cnt[c]; kib[c] += sz / 1024;
        for (unsigned k = 0; k < 4; ++k) if (sz > big[k]) {for (unsigned m = 3; m > k; --m) big[m] = big[m - 1]; big[k] = sz; break;}
    }
    snprintf(line, sizeof line, K("dma used: <=4K %u/%uK <=64K %u/%uK <=512K %u/%uK more %u/%uK"), cnt[0], kib[0], cnt[1], kib[1], cnt[2], kib[2], cnt[3], kib[3]);
    pLog(3, line);
    snprintf(line, sizeof line, K("dma largest used: %u %u %u %u"), big[0], big[1], big[2], big[3]);
    pLog(3, line);
    return nullptr;
}
void arenaFree(void *p) {
    if (!p || (uint8_t *)p < gArena.va || (uint8_t *)p >= gArena.va + gArena.bytes) return;
    const uint32_t off = (uint32_t)((uint8_t *)p - gArena.va);
    for (unsigned i = 0; i < gArena.count; ++i) {
        if (gArena.blocks[i].off != off || !gArena.blocks[i].used) continue;
        gArena.used -= gArena.blocks[i].size;
        gArena.blocks[i].used = false;
        if (i + 1 < gArena.count && !gArena.blocks[i + 1].used) {gArena.blocks[i].size += gArena.blocks[i + 1].size; memmove(&gArena.blocks[i + 1], &gArena.blocks[i + 2], (gArena.count - i - 2) * sizeof(Arena::Block)); --gArena.count;}
        if (i > 0 && !gArena.blocks[i - 1].used) {gArena.blocks[i - 1].size += gArena.blocks[i].size; memmove(&gArena.blocks[i], &gArena.blocks[i + 1], (gArena.count - i - 1) * sizeof(Arena::Block)); --gArena.count;}
        return;
    }
}

uint64_t pNowNs() {uint64_t ns = 0; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns;}
uint64_t pBootNs() {uint64_t ns = 0; absolutetime_to_nanoseconds(mach_continuous_time(), &ns); return ns;}
void pBusyDelayUs(unsigned int us) { IODelay(us); }
uint64_t pNow() {return pNowNs() / 1000000;}
volatile uint32_t gMsiPending;
bool gMsiAttached;
volatile uint32_t gMsiCount, gMsiBits;
// The one MSI predicate (b5): interrupt mode only once a first MSI came through the attached line; polling until then. Keyed on the
// vectors the receiver latched, not on gMsiCount: an interrupt with an empty status (counted too) must not switch off polling.
bool msiTrusted() {return gMsiAttached && gMsiBits;}
void msiWait(unsigned ms);
void pSleep(unsigned ms) {
    if (gMsiAttached && ms > 0) msiWait(ms);
    else IOSleep(ms);
}
// wuji: the board's health check, at most every 100 ms, from the worker (the only thread touching the endpoint). A failure parks the worker
// here, inside the poll, so that the stack makes no further register access (wuji's rule after a fault; a dead link would end in an SError).
uint64_t gHealthAt;
void boardHealth() {
    const uint64_t now = pNow();
    if (now < gHealthAt) return;
    gHealthAt = now + 100;
    const int err = wuji_wifi_board_health();
    if (!err) return;
    native_wifi_mhi[0] = (uint32_t)-30;
    uint32_t f[10] = {};
    if (wuji_wifi_board_fault(f))
        native_wifi_logf(3, K("wifi: board stopped (%d): gfsr %08x cb-fsr %08x far %08x%08x fsynr0 %08x sctlr %08x"), err, f[0], f[2], f[4], f[3], f[5], f[6]);
    else native_wifi_logf(3, K("wifi: board stopped (%d)"), err);
    wuji_wifi_board_done(err);
    for (;;) IOSleep(1000);
}
void pPoll() {
    nw_wifi_irq_mode(msiTrusted());
    const uint32_t pending = __atomic_exchange_n(&gMsiPending, 0u, __ATOMIC_ACQ_REL);
    if (pending) nw_wifi_irq_pending(pending);
    boardHealth();
    nw_wifi_poll();
}
// Each line carries the milliseconds since the first one; a line equal to one of the last sixteen is only counted, so that the messages the driver
// repeats every round (the seven interrupt groups it polls each millisecond, a send that waits for credits) cannot push the history out of the ring.
uint32_t gLogRepeats;
volatile uint32_t *gNwBar;   // the endpoint's registers, for the RAM dump reader
void rddmScan();
extern "C" int boot_log_export_put(uint32_t generation, uint32_t total, uint32_t offset, const void *data, uint32_t size) __attribute__((weak_import));
bool has(const char *s, const char *w) {for (; *s; ++s) {size_t k = 0; while (w[k] && s[k] == w[k]) ++k; if (!w[k]) return true;} return false;}
bool hasRddm(const char *s) {return has(s, K("MHI_CB_EE_RDDM"));}
void pLog(int level, const char *line) {
    // one line per channel would push the start-up messages out of the ring
    if (has(line, K("chan scan list")) || has(line, K("mac channel ["))) {++gLogRepeats; return;}
    // nor may the lines of every received buffer and interrupt (the beacon count is in [wifi-nw])
    if (level >= 7 && (has(line, K("htc rx completion")) || has(line, K("rx ce pipe")) || has(line, K("ext irq:")) || has(line, K("event mgmt rx")) ||
                       has(line, K("mgmt rx event")) || has(line, K("chan info vdev_id")) || has(line, K("scan event foreign channel")))) {++gLogRepeats; return;}
    static uint64_t first;
    static uint32_t recent[16];
    uint32_t h = 2166136261u;
    for (const char *c = line; *c; ++c) h = (h ^ static_cast<uint8_t>(*c)) * 16777619u;
    h ^= static_cast<uint32_t>(level);
    for (uint32_t r : recent) if (r == h) {++gLogRepeats; return;}
    memmove(&recent[1], &recent[0], sizeof recent - sizeof recent[0]);
    recent[0] = h;
    const uint64_t now = pNow();
    if (!first) first = now;
    // wuji: notices and worse also go to the console (the USB live log and the disk log read WUJI_LOG lines)
    if (level <= 6) WUJI_LOG("wuji wifi: nw %u %d %.100s\n", static_cast<uint32_t>(now - first), level, line);
    if (native_wifi_text) {
        const uint32_t i = __atomic_fetch_add(const_cast<uint32_t *>(&native_wifi_text_n), 1u, __ATOMIC_RELAXED) % kTextLines;
        snprintf(native_wifi_text[i], sizeof native_wifi_text[i], K("%u %d %.100s"), static_cast<uint32_t>(now - first), level, line);
        if (level <= 6 && native_wifi_note) {
            const uint32_t j = __atomic_fetch_add(const_cast<uint32_t *>(&native_wifi_note_n), 1u, __ATOMIC_RELAXED) % kNoteLines;
            memcpy(native_wifi_note[j], native_wifi_text[i], sizeof native_wifi_note[j]);
        }
    }
    // when the driver reports a command stuck: what the root port saw (device status, link, advanced error reporting)
    static bool rootShown;
    if (!rootShown && gDbi && has(line, K("stuck: wmi credits"))) {
        rootShown = true;
        char text[112];
        snprintf(text, sizeof text, K("root port: devctl/sta %08x link %08x ue %08x mask %08x ce %08x rootsta %08x src %08x"),
                 gDbi[0x78 / 4], gDbi[0x80 / 4], gDbi[0x104 / 4], gDbi[0x108 / 4], gDbi[0x110 / 4], gDbi[0x130 / 4], gDbi[0x134 / 4]);
        pLog(3, text);
        snprintf(text, sizeof text, K("root port: aer header %08x %08x %08x %08x ltssm-debug %08x"), gDbi[0x11c / 4], gDbi[0x120 / 4], gDbi[0x124 / 4], gDbi[0x128 / 4], gDbi[kPortDebug0 / 4]);
        pLog(3, text);
    }
    // the first time the device reports its RAM dump state: did its DMA fault in the SMMU (global FSR, context FSR, FAR, FSYNR0)?
    static bool faultShown;
    if (!faultShown && hasRddm(line)) {
        faultShown = true;
        uint32_t f[10] = {};
        wuji_wifi_board_fault(f);
        char text[112];
        snprintf(text, sizeof text, K("smmu at rddm: gfsr %08x cb-fsr %08x far %08x%08x fsynr0 %08x sctlr %08x"), f[0], f[2], f[4], f[3], f[5], f[6]);
        pLog(3, text);
        rddmScan();
    }
}

// The device uploads its RAM dump into the buffers of the receive vector table the MHI core programmed at power up. Once the transfer is complete
// the dump is searched for the messages a firmware error leaves (an assertion or fatal error text, or a source file with a line number).
bool printable(uint8_t c) {return c >= 0x20 && c < 0x7f;}
bool looksLikeError(const char *t, size_t n) {
    for (size_t i = 0; i < n; ++i) if (t[i] == '%') return false;   // a format string of the image, not a message
    for (size_t i = 0; i + 3 < n; ++i) {
        if (t[i] == '.' && t[i + 1] == 'c' && t[i + 2] == ':' && t[i + 3] >= '0' && t[i + 3] <= '9') return true;
        if (i + 5 <= n && (!memcmp(t + i, K("ssert"), 5) || !memcmp(t + i, K("SSERT"), 5) || !memcmp(t + i, K("FATAL"), 5))) return true;
        if (i + 8 <= n && !memcmp(t + i, K("rr_fatal"), 8)) return true;
    }
    return false;
}
void rddmScan() {
    volatile uint32_t *m = gNwBar;
    if (!m) return;
    const uint32_t bhie = m[0x2c / 4];
    if (bhie == 0 || bhie > 0x1000 || (bhie & 3)) return;
    uint32_t status = 0;
    unsigned waited = 0;
    for (; waited < 400; ++waited) {status = m[(bhie + 0x78) / 4]; if ((status >> 30) >= 2) break; IOSleep(10);}
    const uint64_t vec = m[(bhie + 0x60) / 4] | (uint64_t)m[(bhie + 0x64) / 4] << 32;
    const uint32_t vecBytes = m[(bhie + 0x68) / 4];
    char text[112];
    snprintf(text, sizeof text, K("rddm upload: status %08x after %u ms, table %llx %u bytes"), status, waited * 10, (unsigned long long)vec, vecBytes);
    pLog(3, text);
    auto toVa = [](uint64_t iova, uint64_t n) -> const uint8_t * {
        if (iova < gArena.iova || iova + n > gArena.iova + gArena.bytes) return nullptr;
        return gArena.va + (iova - gArena.iova);
    };
    const uint8_t *table = toVa(vec, vecBytes);
    if (!table || (status >> 30) != 2) return;
    unsigned found = 0;
    uint64_t scanned = 0;
    uint32_t seen[48] = {};
    for (uint32_t e = 0; e + 16 <= vecBytes && found < 40; e += 16) {
        uint64_t addr, size;
        memcpy(&addr, table + e, 8); memcpy(&size, table + e + 8, 8);
        const uint8_t *seg = toVa(addr, size);
        if (!seg) continue;
        scanned += size;
        for (uint64_t i = 0; i < size && found < 40;) {
            if (!printable(seg[i])) {++i; continue;}
            uint64_t j = i;
            while (j < size && printable(seg[j]) && j - i < 200) ++j;
            const size_t n = (size_t)(j - i);
            if (n >= 10 && looksLikeError(reinterpret_cast<const char *>(seg + i), n)) {
                uint32_t h = 2166136261u;
                for (size_t k = 0; k < n; ++k) h = (h ^ seg[i + k]) * 16777619u;
                bool dup = false;
                for (unsigned k = 0; k < found && k < 48; ++k) if (seen[k] == h) dup = true;
                if (!dup) {
                    seen[found] = h;
                    ++found;
                    char body[85];
                    const size_t len = n < 84 ? n : 84;
                    memcpy(body, seg + i, len); body[len] = 0;
                    snprintf(text, sizeof text, K("rddm %u+%llx: %s"), e / 16, (unsigned long long)i, body);
                    for (char *c = text; *c; ++c) if (!printable((uint8_t)*c)) *c = '?';
                    pLog(3, text);
                }
            }
            i = j;
        }
    }
    snprintf(text, sizeof text, K("rddm scan: %llu bytes, %u messages"), (unsigned long long)scanned, found);
    pLog(3, text);
    // Context: every text in the crash record (segment 0 up to 0x1000), and the runtime log the firmware kept before it (segment 1, 0x78000 on): the
    // first as it is, the second without format strings, 4 bytes per word of the record shown where no text is.
    struct Range {uint32_t seg; uint64_t from, to; size_t min; bool formats;};
    const Range ranges[] = {{0, 0, 0x1000, 4, true}, {0, 0xec00, 0xf400, 4, true}, {1, 0x78000, 0x80000, 12, false}};
    unsigned lines = 0;
    for (const Range &r : ranges) {
        if ((r.seg + 1) * 16 > vecBytes) continue;
        uint64_t addr, size;
        memcpy(&addr, table + r.seg * 16, 8); memcpy(&size, table + r.seg * 16 + 8, 8);
        const uint8_t *seg = toVa(addr, size);
        if (!seg) continue;
        const uint64_t to = r.to < size ? r.to : size;
        for (uint64_t i = r.from; i < to && lines < 160;) {
            if (!printable(seg[i])) {++i; continue;}
            uint64_t j = i;
            while (j < to && printable(seg[j]) && j - i < 200) ++j;
            const size_t n = (size_t)(j - i);
            bool format = false;
            for (size_t k = 0; k < n; ++k) if (seg[i + k] == '%') format = true;
            if (n >= r.min && (r.formats || !format)) {
                char body[85];
                const size_t len = n < 84 ? n : 84;
                memcpy(body, seg + i, len); body[len] = 0;
                snprintf(text, sizeof text, K("rddm-ctx %u+%llx: %s"), r.seg, (unsigned long long)i, body);
                pLog(3, text);
                ++lines;
            }
            i = j;
        }
    }
    // the crash record's first 0x200 bytes as words (registers and addresses sit there)
    {
        uint64_t addr, size;
        memcpy(&addr, table, 8); memcpy(&size, table + 8, 8);
        const uint8_t *seg = toVa(addr, size);
        if (seg && size >= 0x200) for (uint32_t o = 0; o < 0x200; o += 32) {
            uint32_t w[8];
            memcpy(w, seg + o, 32);
            snprintf(text, sizeof text, K("rddm-rec %03x: %08x %08x %08x %08x %08x %08x %08x %08x"), o, w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
            pLog(3, text);
        }
    }
    // The whole dump goes to the boot log's export area, read back on the host: the receive vector table as table.bin and each of its buffers as
    // segNN.bin, in the container the log reader unpacks (SHEXR001 holding an M2VCACH1 file list). Its generation has the top bit set, which keeps
    // a later export from replacing it.
    if (!&boot_log_export_put) return;
    const char *root = K("/rddm");
    const size_t rootLen = strlen(root);
    uint64_t total = 8 + 4 + rootLen + 4, files = 1;
    total += 24 + 9 + vecBytes;
    for (uint32_t e = 0; e + 16 <= vecBytes; e += 16) {
        uint64_t addr, size;
        memcpy(&addr, table + e, 8); memcpy(&size, table + e + 8, 8);
        if (toVa(addr, size)) {total += 24 + 9 + size; ++files;}
    }
    const uint64_t blobBytes = 16 + total;
    uint8_t *blob = blobBytes < (64u << 20) ? static_cast<uint8_t *>(IOMallocData(blobBytes)) : nullptr;
    if (!blob) {pLog(3, K("rddm export: no memory")); return;}
    uint8_t *w = blob;
    auto put = [&w](const void *d, size_t n) {memcpy(w, d, n); w += n;};
    auto put32 = [&put](uint32_t v) {put(&v, 4);};
    auto file = [&](const char *name, const uint8_t *d, uint64_t n) {
        const uint32_t head[4] = {(uint32_t)strlen(name), 0644, 0, 0};
        put(head, 16); put(&n, 8); put(name, strlen(name)); put(d, n);
    };
    put(K("SHEXR001"), 8); put32((uint32_t)total); put32(0);
    put(K("M2VCACH1"), 8); put32((uint32_t)rootLen); put(root, rootLen); put32((uint32_t)files);
    file(K("table.bin"), table, vecBytes);
    for (uint32_t e = 0; e + 16 <= vecBytes; e += 16) {
        uint64_t addr, size;
        memcpy(&addr, table + e, 8); memcpy(&size, table + e + 8, 8);
        const uint8_t *seg = toVa(addr, size);
        if (!seg) continue;
        char name[16];
        snprintf(name, sizeof name, K("seg%02u.bin"), e / 16);
        file(name, seg, size);
    }
    const uint32_t generation = 0x80000000u | (uint32_t)(pNow() & 0x7fffffff);
    const int rc = (uint64_t)(w - blob) == blobBytes ? boot_log_export_put(generation, (uint32_t)blobBytes, 0, blob, (uint32_t)blobBytes) : -100;
    IOFreeData(blob, blobBytes);
    snprintf(text, sizeof text, K("rddm export: %llu bytes in %llu files, result %d"), (unsigned long long)blobBytes, (unsigned long long)files, rc);
    pLog(3, text);
}
void pHalt() {for (;;) IOSleep(1000);}
void *hAlloc(size_t n) {
    uint8_t *p = static_cast<uint8_t *>(IOMallocData(n + 16));
    if (!p) return nullptr;
    *reinterpret_cast<size_t *>(p) = n + 16;
    return p + 16;
}
void hFree(void *q) {
    if (!q) return;
    uint8_t *p = static_cast<uint8_t *>(q) - 16;
    IOFreeData(p, *reinterpret_cast<size_t *>(p));
}
void *pDmaAlloc(size_t n, uint64_t *bus) {return arenaAlloc(n, bus);}
void pDmaFree(size_t, void *p, uint64_t) {arenaFree(p);}
uint64_t pDmaMap(void *p, size_t, int) {
    if ((uint8_t *)p < gArena.va || (uint8_t *)p >= gArena.va + gArena.bytes) return 0;
    return gArena.iova + (uint64_t)((uint8_t *)p - gArena.va);
}
// The arena's CPU mapping is normal non-cacheable (WujiWifi.c) and the SMMU attributes are NC: nothing to maintain.
void pDmaSync(uint64_t, size_t, int) {}

// Data-backed firmware files, each read once and kept for the boot. wuji: 16 slots (sheng 8): negative lookups take a slot too, and ath12k
// asks for firmware-2.bin, amss, m3, aux_ucode, board-2, board, regdb, the QDSS file and join.txt.
struct FwCache {char name[32]; uint8_t *data; size_t size; bool tried;} gFw[16];
// The ath12k file names (hw2.0 layout) onto Android's Peach v2 files (/vendor/firmware_mnt/image/peach/, ueventd in android-dmesg). m3 is the
// PHY microcode (QMI M3_INFO 0x3C) and aux_ucode the AUX microcode (0x5A), as pudding's PeachWlfw.c sends them; board.bin (API 1) is bdwlan.elf,
// the file Android loads (board_id 0xff); the containers board-2.bin and firmware-2.bin do not exist, so ath12k falls back to the raw files.
// nullptr: no such file. Any other name passes as it is (regdb.bin, join.txt, the Peach names themselves).
const char *fwAlias(const char *base) {
    if (!strcmp(base, K("amss.bin"))) return K("amss20.bin");
    if (!strcmp(base, K("m3.bin"))) return K("phy_ucode20.elf");
    if (!strcmp(base, K("aux_ucode.bin"))) return K("aux_ucode20.elf");
    if (!strcmp(base, K("board.bin"))) return K("bdwlan.elf");
    if (!strcmp(base, K("qdss.cfg"))) return K("qdss_trace_config_v2.cfg");
    if (!strcmp(base, K("board-2.bin")) || !strcmp(base, K("firmware-2.bin"))) return nullptr;
    return base;
}
// The radio's address, as sheng's boardMac (package/WifiProbe.cpp:959) exactly: a locally administered unicast address made from
// /chosen/unique-chip-id (FNV-1a), the same at every boot, and the same for the device tree (publishMac), MobileGestalt (WifiAddressData)
// and the firmware (wlan_mac.bin, macFile). Android's factory wlan_mac.bin is the device identity and is never staged (porting.toml), so
// it is not looked for: a Data file read here could not be there yet at the late probe (wuji_wifi_publish_mac) and would split the
// address the device tree got from the one the firmware gets. The address is never logged.
bool boardMac(uint8_t m[6]) {
    IORegistryEntry *chosen = IORegistryEntry::fromPath(K("/chosen"), gIODTPlane);
    OSData *id = chosen ? OSDynamicCast(OSData, chosen->getProperty(K("unique-chip-id"))) : nullptr;
    uint64_t seed = 0;
    if (id && id->getLength() >= sizeof seed) memcpy(&seed, id->getBytesNoCopy(), sizeof seed);
    OSSafeReleaseNULL(chosen);
    if (!seed) return false;
    uint64_t h = 0xcbf29ce484222325ull;
    for (unsigned i = 0; i < 8; ++i) h = (h ^ ((seed >> (8 * i)) & 0xff)) * 0x100000001b3ull;
    for (unsigned i = 0; i < 6; ++i) m[i] = (uint8_t)(h >> (8 * i));
    m[0] = (uint8_t)((m[0] & 0xfe) | 0x02);
    return true;
}
int macFile(const uint8_t **data, size_t *size) {
    static char text[40]; static size_t len;
    if (!len) {
        uint8_t m[6];
        if (!boardMac(m)) return -1;
        len = (size_t)snprintf(text, sizeof text, K("address=%02x%02x%02x%02x%02x%02x\n"), m[0], m[1], m[2], m[3], m[4], m[5]);
    }
    *data = (const uint8_t *)text; *size = len;
    return 0;
}
// The system's own record of the Wi-Fi address, as a boot loader leaves it in the device tree: the wireless daemon derives every network's
// private address from it (MobileGestalt WifiAddressData) and aborts a join without it. /arm-io/wlan exists once the board DTS has the wlan node.
// Returns a bit per property that holds the address afterwards (1 /chosen, 2 /arm-io/wlan); 0 without a unique-chip-id.
unsigned publishMac() {
    uint8_t m[6];
    if (!boardMac(m)) return 0;
    unsigned have = 0;
    if (IORegistryEntry *chosen = IORegistryEntry::fromPath(K("/chosen"), gIODTPlane)) {
        if (chosen->getProperty(K("mac-address-wifi0")) || chosen->setProperty(K("mac-address-wifi0"), m, sizeof m)) have |= 1;
        chosen->release();
    }
    if (IORegistryEntry *wlan = IORegistryEntry::fromPath(K("/arm-io/wlan"), gIODTPlane)) {
        if (wlan->getProperty(K("local-mac-address")) || wlan->setProperty(K("local-mac-address"), m, sizeof m)) have |= 2;
        wlan->release();
    } else native_wifi_logf(4, K("wifi: no /arm-io/wlan in the device tree (board DTS wlan node): wifid's condition fails"));
    return have;
}
int pFwGet(const char *path, const uint8_t **data, size_t *size) {
    const char *base = path;
    for (const char *c = path; *c; ++c) if (*c == '/') base = c + 1;
    if (!strcmp(base, K("wlan_mac.bin"))) return macFile(data, size);
    const char *file = fwAlias(base);
    if (!file) return -1;
    char want[32]; strlcpy(want, base, sizeof want);
    FwCache *slot = nullptr;
    for (auto &f : gFw) {if (f.tried && !strncmp(f.name, want, sizeof f.name)) {slot = &f; break;} }
    if (!slot) for (auto &f : gFw) if (!f.tried) {slot = &f; strlcpy(f.name, want, sizeof f.name); f.tried = true; break;}
    if (!slot) return -1;
    if (!slot->data && slot->size == 0) {
        const int error = sheng_wifi_firmware_read(file, &slot->data, &slot->size);
        if (error) return -1;
        native_wifi_logf(6, K("wifi: Data firmware %s (%s) bytes %zu"), file, want, slot->size);
    }
    if (!slot->data) return -1;
    *data = slot->data; *size = slot->size;
    return 0;
}

struct Fw {const uint8_t *image; uint32_t amssSize;};
bool findFirmware(Fw &f) {
    for (unsigned i = 0; i < 240; ++i) {
        size_t size = 0;
        if (!pFwGet(K("amss.bin"), &f.image, &size) && size <= UINT32_MAX) {
            f.amssSize = static_cast<uint32_t>(size); return size != 0;
        }
        IOSleep(500);
    }
    return false;
}

// Configuration space of the endpoint (WujiWifi.c: 32-bit accesses through the iATU window, its fault latch); offsets with bit 31 set are
// relative to the PCI Express capability.
uint32_t gPcieCap, gMsiCap;
int pCfgRead(int off, int size, uint32_t *v) {return -wuji_wifi_board_cfg_read(off, size, v);}
int pCfgWrite(int off, int size, uint32_t v) {return -wuji_wifi_board_cfg_write(off, size, v);}
int pMsiTarget(uint32_t *lo, uint32_t *hi, uint32_t *data) {*lo = (uint32_t)gArena.iova; *hi = (uint32_t)(gArena.iova >> 32); *data = 0; return 0;}
}  // namespace

// The network side (WifiNet.cpp): its classes are registered with the kernel's module like the other late classes, then the interface is made.
extern "C" void native_wifi_logf(int level, const char *fmt, ...) {
    char line[160]; va_list ap; va_start(ap, fmt); vsnprintf(line, sizeof line, fmt, ap); va_end(ap);
    pLog(level, line);
}
namespace {
void netStart() {
    struct nw_wifi_status status; nw_wifi_status_get(&status);
    if (!&sheng_wifi_net_start || !&native_wifi_net_static_init) {native_wifi_logf(3, K("wifi: network side (WifiNet.cpp) not in this build")); return;}
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {native_wifi_logf(3, K("wifi: network classes: no module handle")); return;}
    native_wifi_net_static_init();
    const OSReturn r = OSMetaClass::postModLoad(handle);
    if (r) {native_wifi_logf(3, K("wifi: network classes not registered: %d"), (int)r); return;}
    sheng_wifi_net_start(status.mac);
}

// ---- the endpoint's MSIs as a real interrupt ----
// The root complex's own MSI receiver (DesignWare iMSI): an inbound write to the address in MSI_ADDR is taken by the controller instead of
// memory, sets bit <data> of controller 0's status and raises PCIe0's "msi0" line (SPI 141, level). The address is the arena's first page,
// the one the endpoint was already given as its MSI target, so nothing changes for the driver. The handler clears the status and wakes
// the WiFi thread, which otherwise sleeps: no polling while the link is quiet.
constexpr uint32_t kMsiAddrLo = 0x820, kMsiAddrHi = 0x824, kMsiEnable0 = 0x828, kMsiMask0 = 0x82c, kMsiStatus0 = 0x830, kMsiSpi = 141;
volatile uint32_t gMsiWake;
// wuji: two routes to the CPU, counted apart (the next boot tells which one Gunyah delivers):
//  - "msi0" = SPI 141 (kaanapali.dtsi msi0..msi7 = SPI 141..148, level). Not in wuji's Android DT, whose PCIe0 lists only
//    int_global_int (SPI 140) and INTx and sends MSIs to the GIC ITS (msi-map); every earlier boot latched vectors in the receiver
//    (wujistore-tcp-2: iMSI status 00002d7c) and saw none on SPI 141, while SPIs that DT lists (GPU 300) arrive.
//  - the global interrupt, SPI 140 (DT int_global_int <0 0x8c 4>): PARF INT_ALL events 23..30 are MSI_0..MSI_7 (Qualcomm pci-msm.c,
//    enum msm_pcie_irq_event; msm_pcie_enable unmasks them in PCIE20_PARF_INT_ALL_MASK 0x22c, clears through INT_ALL_CLEAR 0x228).
//    Only those eight are unmasked here; boot argument wifi-msi-global=0 leaves the global interrupt alone.
constexpr uint32_t kParfIntStatus = 0x224, kParfIntClear = 0x228, kParfIntMask = 0x22c, kParfMsiBits = 0xffu << 23, kGlobalSpi = 140;
volatile uint32_t gMsiVia141, gMsiVia140, gParfSeen;
bool gGlobalAttached;
void msiTake(uint32_t status);
void msiIrq(void *) {
    gMsiVia141 = gMsiVia141 + 1;
    msiTake(gDbi[kMsiStatus0 / 4]);
}
void globalIrq(void *) {
    const uint32_t events = gParf[kParfIntStatus / 4] & gParf[kParfIntMask / 4];
    const uint32_t status = gDbi[kMsiStatus0 / 4];
    if (status) gDbi[kMsiStatus0 / 4] = status;               // the receiver first: its level would set the event again
    if (events) gParf[kParfIntClear / 4] = events;
    __asm__ volatile("dsb sy" ::: "memory");
    gParfSeen = gParfSeen | events;
    gMsiVia140 = gMsiVia140 + 1;
    static uint32_t empty;
    empty = (events | status) ? 0 : empty + 1;
    if (empty > 10000) {gParf[kParfIntMask / 4] = gParf[kParfIntMask / 4] & ~kParfMsiBits; gGlobalAttached = false;}
    msiTake(status);
}
void msiTake(uint32_t status) {
    if (status) gDbi[kMsiStatus0 / 4] = status;   // write-one-to-clear: the level line drops before the end of interrupt
    gMsiCount = gMsiCount + 1;
    gMsiBits = gMsiBits | status;
    __atomic_fetch_or(&gMsiPending, status, __ATOMIC_RELEASE);
    // a line with nothing to clear would storm: turn the receiver off and let the loop poll again
    static uint32_t empty;
    empty = status ? 0 : empty + 1;
    if (empty > 100000) {gDbi[kMsiEnable0 / 4] = 0; gMsiAttached = false;}
    __atomic_store_n(&gMsiWake, 1u, __ATOMIC_RELEASE);
    thread_wakeup(event_t(&gMsiWake));
}
int msiAttach() {
    if (!armcpu_spi_attach) return -78;
    if (!gDbi) return -12;
    WUJI_LOG("wuji wifi: next: first access to PCIe0 DBI iMSI 0x820-0x830 (dm_core 0x4_0000_0000), then GIC SPI %u\n", kMsiSpi);
    IOSleep(20);
    gDbi[kMsiAddrLo / 4] = uint32_t(gArena.iova);
    gDbi[kMsiAddrHi / 4] = uint32_t(gArena.iova >> 32);
    gDbi[kMsiMask0 / 4] = 0;
    gDbi[kMsiEnable0 / 4] = 0xffffffffu;
    __asm__ volatile("dsb sy" ::: "memory");
    uint32_t readback = 0; uint64_t router = 0;
    const int rc = armcpu_spi_attach(32 + kMsiSpi, false, msiIrq, nullptr, &readback, &router);
    uint32_t global = 1; PE_parse_boot_argn(K("wifi-msi-global"), &global, sizeof global);
    int grc = -1; uint32_t greadback = 0; uint64_t grouter = 0;
    if (global && gParf) {
        gParf[kParfIntClear / 4] = kParfMsiBits;
        gParf[kParfIntMask / 4] = gParf[kParfIntMask / 4] | kParfMsiBits;
        __asm__ volatile("dsb sy" ::: "memory");
        grc = armcpu_spi_attach(32 + kGlobalSpi, false, globalIrq, nullptr, &greadback, &grouter);
        gGlobalAttached = grc == 0;
        if (!gGlobalAttached) gParf[kParfIntMask / 4] = gParf[kParfIntMask / 4] & ~kParfMsiBits;
    }
    native_wifi_logf(6, K("wifi: global SPI %u for MSIs: attach %d readback %x router %llx; PARF mask %08x status %08x"), kGlobalSpi, grc,
                     greadback, (unsigned long long)grouter, gParf ? gParf[kParfIntMask / 4] : 0u, gParf ? gParf[kParfIntStatus / 4] : 0u);
    gMsiAttached = rc == 0 || gGlobalAttached;
    native_wifi_logf(6, K("wifi: iMSI addr %08x:%08x enable %08x mask %08x status %08x; SPI %u attach %d readback %x router %llx"),
                     gDbi[kMsiAddrHi / 4], gDbi[kMsiAddrLo / 4], gDbi[kMsiEnable0 / 4], gDbi[kMsiMask0 / 4], gDbi[kMsiStatus0 / 4], kMsiSpi, rc,
                     readback, (unsigned long long)router);
    return rc;
}
// wuji: delivery of SPI 141 through Gunyah is not proven. The stack is polled from the start (msiTrusted, no 10 s stall); the first MSI
// switches it to interrupts (pPoll) and is logged once. With none in the first 10 s after the attach the receiver goes off, as before,
// and one line says what the receiver latched and what reached the MSI page (which half failed: the SM8850 MSI routing study).
uint64_t gMsiAttachedAt;
bool gMsiChecked;
void msiConfirm() {
    if (gMsiChecked || !gMsiAttached) return;
    if (gMsiBits) {
        gMsiChecked = true;
        native_wifi_logf(6, K("wifi: MSI delivery confirmed: %u interrupts, vectors %08x (SPI 141: %u, global SPI 140: %u, PARF events %08x)"),
                         gMsiCount, gMsiBits, gMsiVia141, gMsiVia140, gParfSeen);
        return;
    }
    if (pNow() < gMsiAttachedAt + 10000) return;
    gMsiChecked = true;
    const uint32_t status = gDbi[kMsiStatus0 / 4];
    uint32_t page[2]; memcpy(page, gArena.va, sizeof page);
    const uint32_t parf = gParf ? gParf[kParfIntStatus / 4] : 0u, mask = gParf ? gParf[kParfIntMask / 4] : 0u;
    gDbi[kMsiEnable0 / 4] = 0;
    if (gParf) gParf[kParfIntMask / 4] = mask & ~kParfMsiBits;
    gMsiAttached = false; gGlobalAttached = false;
    native_wifi_logf(3, K("wifi: no MSI on SPI %u or %u in 10 s (iMSI status %08x, PARF status %08x mask %08x, calls %u/%u, MSI page %08x %08x): polling"),
                     kMsiSpi, kGlobalSpi, status, parf, mask, gMsiVia141, gMsiVia140, page[0], page[1]);
}
// Sleeps until an MSI, a frame to send (sheng_wifi_wake) or ms milliseconds pass; returns at once if one came since the last wait.
void msiWait(unsigned ms) {
    if (__atomic_exchange_n(&gMsiWake, 0u, __ATOMIC_ACQ_REL)) return;
    assert_wait_timeout(event_t(&gMsiWake), THREAD_UNINT, ms, NSEC_PER_MSEC);
    if (__atomic_exchange_n(&gMsiWake, 0u, __ATOMIC_ACQ_REL)) {clear_wait(current_thread(), THREAD_AWAKENED); return;}
    thread_block(THREAD_CONTINUE_NULL);
    __atomic_store_n(&gMsiWake, 0u, __ATOMIC_RELEASE);
}
}  // namespace
// The network side calls this after it queued a frame: the WiFi thread sends it now instead of at its next wake.
extern "C" void sheng_wifi_wake(void) {__atomic_store_n(&gMsiWake, 1u, __ATOMIC_RELEASE); thread_wakeup(event_t(&gMsiWake));}
namespace {

struct ControlClient {uint64_t session; uint32_t unit;};
kern_ctl_ref gControlRef;
IOLock *gControlLock;
ControlClient *gControlClient;
errno_t controlError(int status) {
    switch (status) {
        case NW_CONTROL_OK: return 0;
        case NW_CONTROL_INVALID: return EINVAL;
        case NW_CONTROL_BUSY: return EWOULDBLOCK;
        case NW_CONTROL_NOT_READY: return ENXIO;
        case NW_CONTROL_AUTH_FAILED: return EACCES;
        case NW_CONTROL_TIMED_OUT: return ETIMEDOUT;
        case NW_CONTROL_UNSUPPORTED: return EOPNOTSUPP;
        case NW_CONTROL_NO_MEMORY: return ENOBUFS;
        case NW_CONTROL_NOT_FOUND: return ENOENT;
        case NW_CONTROL_STALE: return ESTALE;
        default: return EIO;
    }
}
errno_t controlConnect(kern_ctl_ref, sockaddr_ctl *address, void **information) {
    auto *owner = static_cast<ControlClient *>(IOMalloc(sizeof(ControlClient)));
    if (!owner) return ENOMEM;
    const int status = nw_wifi_control_attach(&owner->session);
    if (status) {IOFree(owner, sizeof(*owner)); return controlError(status);}
    owner->unit = address->sc_unit;
    IOLockLock(gControlLock); gControlClient = owner; IOLockUnlock(gControlLock);
    *information = owner; return 0;
}
errno_t controlDisconnect(kern_ctl_ref, uint32_t, void *information) {
    // XNU invokes disconnect after a failed connect, with no client context.
    if (!information) return 0;
    auto *owner = static_cast<ControlClient *>(information);
    nw_wifi_control_detach(owner->session);
    IOLockLock(gControlLock); if (gControlClient == owner) gControlClient = nullptr; IOLockUnlock(gControlLock);
    IOFree(owner, sizeof(*owner)); return 0;
}
int controlReadMbuf(void *source, void *destination, size_t length) {
    return mbuf_copydata(static_cast<mbuf_t>(source), 0, length, destination);
}
errno_t controlReceive(kern_ctl_ref, uint32_t, void *information, mbuf_t packet, int) {
    auto *owner = static_cast<ControlClient *>(information);
    const int status = nw_wifi_control_receive(owner->session, mbuf_pkthdr_len(packet), controlReadMbuf, packet);
    mbuf_freem(packet); return controlError(status);
}
void controlReceived(kern_ctl_ref, uint32_t, void *information, int) {
    nw_wifi_control_writable(static_cast<ControlClient *>(information)->session);
}
errno_t controlGetOption(kern_ctl_ref, uint32_t, void *information, int option, void *bytes, size_t *length) {
    if (option != NW_CONTROL_GET_SESSION) return ENOPROTOOPT;
    if (!length) return EINVAL;
    if (!bytes || *length < sizeof(uint64_t)) {*length = sizeof(uint64_t); return EMSGSIZE;}
    const uint64_t session = static_cast<ControlClient *>(information)->session;
    memcpy(bytes, &session, sizeof(session)); *length = sizeof(session); return 0;
}
int controlSend(void *, uint64_t session, const void *bytes, size_t length) {
    IOLockLock(gControlLock);
    const bool active = gControlClient && gControlClient->session == session;
    const uint32_t unit = active ? gControlClient->unit : 0;
    IOLockUnlock(gControlLock);
    if (!active) return NW_CONTROL_SEND_CLOSED;
    // No adapter lock is held while the socket layer takes its own locks.
    const errno_t result = ctl_enqueuedata(gControlRef, unit, const_cast<void *>(bytes), length, CTL_DATA_EOR);
    if (!result) return NW_CONTROL_SEND_OK;
    if (result == ENOBUFS || result == EWOULDBLOCK) return NW_CONTROL_SEND_AGAIN;
    return NW_CONTROL_SEND_CLOSED;
}
void controlWake(void *) {sheng_wifi_wake();}
int controlStart() {
    if (gControlRef) return 0;
    if (!gControlLock) gControlLock = IOLockAlloc();
    if (!gControlLock) return ENOMEM;
    kern_ctl_reg registration{};
    snprintf(registration.ctl_name, sizeof(registration.ctl_name), K("%s"), K(NW_CONTROL_NAME));
    registration.ctl_flags = CTL_FLAG_PRIVILEGED | CTL_FLAG_REG_EXTENDED;
    registration.ctl_sendsize = 256 * 1024; registration.ctl_recvsize = 512 * 1024;
    registration.ctl_connect = controlConnect; registration.ctl_disconnect = controlDisconnect;
    registration.ctl_send = controlReceive; registration.ctl_getopt = controlGetOption; registration.ctl_rcvd = controlReceived;
    const errno_t result = ctl_register(&registration, &gControlRef);
    if (result) return result;
    const nw_control_transport transport{nullptr, controlSend, controlWake};
    const int status = nw_wifi_control_transport_set(&transport);
    if (status) {ctl_deregister(gControlRef); gControlRef = nullptr; return controlError(status);}
    return 0;
}

// b10 (perf P7): while no MSI is trusted the worker polled every 1 ms for good, ~840 rounds/s and 4-7 % of a core with nothing to do
// (apfs-131: "worker rounds 25364 ... cpu-ms 1336 ... frames 0 interrupts 0" every 30 s, never associated). It now backs off once the
// interface is up, the station is off or idle (no scan, authentication, association or link), no disconnect or power change is
// draining and the step has had nothing to do for kBackoffAfterMs: it sleeps until the module's next timer, at most kBackoffMs
// (kDeepBackoffMs after kDeepAfterMs quiet), in msiWait, which returns at once on an MSI or sheng_wifi_wake (a frame queued by
// WifiNet.cpp, a control request from wifid: scan, join, power). Any busy step, a scan count change or another station state goes
// straight back to 1 ms. The module's own timer need is read with its interrupt polling briefly off (nw_wifi_wait_ms answers 1 in
// polling mode). wuji-f 0x40000000 (WUJI_F_WIFI_POLL_1MS) keeps the old 1 ms loop. The real fix stays MSI delivery, then ASPM L1.
constexpr uint64_t kBackoffAfterMs = 2000, kDeepAfterMs = 30000;
constexpr unsigned kBackoffMs = 10, kDeepBackoffMs = 20;
struct Backoff {bool off; uint64_t activeAt; uint32_t scans; uint64_t waits, sleptMs;};
// Milliseconds to sleep now (0: poll again after the usual 1 ms).
unsigned idleBackoff(Backoff &b, bool netDone) {
    const uint64_t now = pNow();
    const uint32_t scans = nw_wifi_stats.scans;
    if (b.off || !netDone || scans != b.scans) {b.scans = scans; b.activeAt = now; return 0;}
    if (now - b.activeAt < kBackoffAfterMs) return 0;
    nw_wifi_status st{}; nw_wifi_status_get(&st);
    if ((st.state != NW_STA_OFF && st.state != NW_STA_IDLE) || nw_wifi_teardown_pending()) {b.activeAt = now; return 0;}
    nw_wifi_irq_mode(1);   // the timers' own wait, not the polling mode's 1
    const unsigned wait = nw_wifi_wait_ms(now - b.activeAt >= kDeepAfterMs ? kDeepBackoffMs : kBackoffMs);
    nw_wifi_irq_mode(msiTrusted());
    return wait > 1 ? wait : 0;
}

void wifiStack(const wuji_wifi_ep &ep, const wuji_wifi_arena &arena) {
    volatile uint32_t *st = native_wifi_mhi;
    if (!arenaInit(arena)) {st[0] = (uint32_t)-11; return;}
    pLog(6, K("wifi: DMA window mapped uncached"));   // wuji: always normal non-cacheable (WujiWifi.c)
    uint32_t diagnostics = 0; PE_parse_boot_argn(K("log-wifi"), &diagnostics, sizeof diagnostics);
    // log-wifi=1: what reading the window costs the CPU next to ordinary memory. Every received frame is read out of the window once
    // (the copy into the stack's buffer), and the driver reads its descriptors and headers there.
    if (diagnostics) {
        constexpr size_t kProbe = 256 * 1024;
        if (uint8_t *plain = static_cast<uint8_t *>(IOMallocData(2 * kProbe))) {
            memset(plain, 0x5a, 2 * kProbe);
            const uint64_t began = pNowNs(); memcpy(plain, gArena.va + 4096, kProbe);
            const uint64_t middle = pNowNs(); memcpy(plain, plain + kProbe, kProbe);
            const uint64_t ended = pNowNs();
            native_wifi_logf(6, K("wifi: reading 256 KiB of the DMA window %llu us, of ordinary memory %llu us"), (middle - began) / 1000, (ended - middle) / 1000);
            IOFreeData(plain, 2 * kProbe);
        }
    }
    gPcieCap = ep.pcie_cap; gMsiCap = ep.msi_cap;   // sheng findCaps: WujiWifi.c walked the list at link-up
    if (!gPcieCap || !gMsiCap) {st[0] = (uint32_t)-12; return;}
    static const struct lx_platform plat = {pNow, pSleep, pPoll, pLog, pHalt, hAlloc, hFree, pDmaAlloc, pDmaFree, pDmaMap, pDmaSync, pFwGet, pNowNs, pBootNs, pBusyDelayUs, _disable_preemption, _enable_preemption};
    nw_wifi_set_platform(&plat);
    static struct nw_board board;
    gNwBar = static_cast<volatile uint32_t *>(ep.bar);
    board.bar = const_cast<void *>(ep.bar); board.bar_len = ep.bar_len; board.device_id = ep.device_id; board.msi_cap = (uint16_t)gMsiCap; board.irq_base = 1000;
    board.cfg_read = pCfgRead; board.cfg_write = pCfgWrite; board.msi_target = pMsiTarget; board.map_phys = nullptr;
    board.diagnostics = diagnostics;   // log-wifi=1: the module also asks the firmware for its receive statistics ("wifi: fw stats" lines)
    { uint32_t mrrs = 512; PE_parse_boot_argn(K("wifi-mrrs"), &mrrs, sizeof mrrs); board.pci_mrrs = static_cast<uint16_t>(mrrs); }
    st[0] = 20;
    Fw firmware{};
    if (!findFirmware(firmware)) {   // found before the link came up (the thread waits for it): only a check here
        native_wifi_logf(3, K("wifi: Data firmware unavailable at %s"), K(SHENG_WIFI_FIRMWARE_ROOT));
        st[0] = (uint32_t)-2; return;
    }
    const int control = controlStart();
    if (control) native_wifi_logf(3, K("wifi: control endpoint registration failed: %d"), control);
    WUJI_LOG("wuji wifi: next: Ath12kWifi start (device %#x, BAR0 raw MMIO, MSI cap %#x, arena %#zx at IOVA %#llx)\n", ep.device_id, gMsiCap,
             gArena.bytes, (unsigned long long)gArena.iova);
    IOSleep(20);
    const int r = nw_wifi_start(&plat, &board);
    st[0] = r ? (uint32_t)(0x80000000u | (uint32_t)(-r & 0xffff)) : 21;
    if (r) {
        // wuji: nothing to step without a started driver (sheng steps on): bus mastering goes off again; the arena stays mapped for the boot.
        native_wifi_logf(3, K("wifi: Ath12kWifi start failed: %d (device %04x: the stack needs a WCN7860 definition)"), r, ep.device_id);
        (void)wuji_wifi_board_master(0);
        return;
    }
    bool netDone = false;
    // The loop polls every millisecond until an MSI has come through the attached line (msiTrusted, b5: docs network.md step 6); then it
    // runs on interrupts: it sleeps until the endpoint signals, a frame is queued to send or the module's next timer may be due (10 ms),
    // and goes round again at once while frames move.
    const int msi = msiAttach();
    gMsiAttachedAt = pNow();
    nw_wifi_irq_mode(msiTrusted());
    pLog(6, msi ? K("wifi: MSI line not attached, polling") : K("wifi: MSI line attached (SPI 141), polling until the first MSI"));
    if (msi) native_wifi_logf(4, K("wifi: MSI attach result %d"), msi);
    uint64_t nextReport = 0, sliceStarted = pNowNs(), reportStarted = sliceStarted;
    uint64_t activeNs = 0, longestStep = 0, rounds = 0, yields = 0, reportedCpu = thread_get_runtime_self();
    uint32_t reportedFrames = 0, reportedMsis = 0;
    Backoff backoff{};
    backoff.off = (wuji_wifi_board_flags() & WUJI_F_WIFI_POLL_1MS) != 0;
    pLog(6, backoff.off ? K("wifi: idle back-off off (wuji-f 0x40000000): 1 ms polling until an MSI")
                        : K("wifi: idle back-off 10/20 ms while polling with the station off or idle"));
    for (uint64_t n = 0;; ++n) {
        const uint64_t began = pNowNs();
        const int busy = nw_wifi_step();
        const uint64_t stepNs = pNowNs() - began;
        activeNs += stepNs; rounds++;
        if (stepNs > longestStep) longestStep = stepNs;
        if (!netDone && nw_wifi_stats.stage >= 4) {netDone = true; netStart();}
        msiConfirm();
        if (!busy) {
            if (msiTrusted()) {const unsigned wait = nw_wifi_wait_ms(1000); if (wait) msiWait(wait);}
            else if (const unsigned wait = idleBackoff(backoff, netDone)) {
                const uint64_t from = pNow();
                msiWait(wait);
                backoff.waits++; backoff.sleptMs += pNow() - from;
            } else {
                IOSleep(1);
            }
            sliceStarted = pNowNs();
        } else {
            backoff.activeAt = pNow();   // frames move: the 1 ms loop for at least kBackoffAfterMs after the last busy step
            if (pNowNs() - sliceStarted >= 4000000) {
                // Let ready network/input threads run between sustained batches.
                // This checks pending preemption without adding a fixed sleep.
                thread_yield_to_preemption(); yields++; sliceStarted = pNowNs();
            }
        }
        const uint64_t now = pNow();
        if (now >= nextReport) {
            nextReport = now + 30000;
            native_wifi_logf(6, K("wifi: %u MSIs so far, vectors seen %08x"), gMsiCount, gMsiBits);
            native_wifi_logf(6, K("wifi: DMA used %zu peak %zu total %zu failures %u"), gArena.used, gArena.peak, gArena.bytes, gArena.failures);
            nw_control_stats cs{}; nw_wifi_control_stats_get(&cs);
            native_wifi_logf(6, K("wifi: control owner %llu opens %llu closes %llu last %u status %u"), cs.active_session, cs.connections, cs.disconnections, cs.last_operation, cs.last_status);
            char link[128]; nw_wifi_link_state(link, sizeof(link));
            if (link[0]) native_wifi_logf(6, K("wifi: link %s"), link);
            const uint64_t end = pNowNs(), elapsed = end - reportStarted;
            native_wifi_logf(6, K("wifi: worker rounds %llu active-permille %llu max-step-us %llu yields %llu"),
                            rounds, elapsed ? activeNs * 1000 / elapsed : 0, longestStep / 1000, yields);
            // What this thread cost in that time and what it moved: its processor time (the steps' time above includes their
            // waits), the frames handed to the network side and the interrupts that woke it.
            const uint64_t cpu = thread_get_runtime_self(); uint64_t cpuNs = 0; absolutetime_to_nanoseconds(cpu - reportedCpu, &cpuNs);
            const uint32_t frames = nw_wifi_stats.frames, msis = gMsiCount;
            native_wifi_logf(6, K("wifi: worker cpu-ms %llu step-ms %llu frames %u interrupts %u back-off %llu ms in %llu waits"),
                            cpuNs / 1000000, activeNs / 1000000, frames - reportedFrames, msis - reportedMsis, backoff.sleptMs, backoff.waits);
            backoff.sleptMs = backoff.waits = 0;
            reportedCpu = cpu; reportedFrames = frames; reportedMsis = msis;
            activeNs = longestStep = rounds = yields = 0; reportStarted = end;
        }
        if ((n & 63) == 0) st[1] = nw_wifi_stats.stage | nw_wifi_stats.scans << 8 | nw_wifi_stats.bss_seen << 16;
    }
}

// The board's stages (WujiWifi.c), then the stack. TouchProbe.cpp's thread writes apps-SMMU SMRs (20 s after its start); the bounded
// touch wait below lets it finish first, and every free-SMR pick (touch, Wi-Fi, audio) now holds Sm8850Gcc.c's apps-SMMU lock. The fixed
// 25 s sleep that duplicated the wait is gone (b5 R1). (Its L4B_E0 RPMh vote shares Sm8850Platform/Sm8850Rpmh.c's lock.)
void fail(int stage, int err) {native_wifi_stats[0] = (uint32_t)-stage; native_wifi_stats[1] = (uint32_t)err; wuji_wifi_board_done(err);}
void wifiThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), K("wifi"));
    unsigned touch = 0;
    PE_parse_boot_argn(K("wuji-touch"), &touch, sizeof(touch));
    // Its step 2 never returns while touch works (touchLoop): [4] (detect tries) is set after its RPMh vote and SMR writes.
    for (unsigned s = 0; touch == 2 && wuji_touch_stats[0] >= 0 && wuji_touch_stats[0] < 4 && !wuji_touch_stats[4] && s < 60; s++)
        IOSleep(1000);
    const uint32_t f = wuji_wifi_board_flags();
    const bool stack = (f & WUJI_F_WIFI_STACK) && !(f & WUJI_F_WIFI_SURVEY);
    WUJI_LOG("wuji wifi: start, wuji-f %#x (touch state %d), %s\n", f, wuji_touch_stats[0], stack ? K("official stack (Ath12kWifi)") : K("survey and link only"));
    native_wifi_stats[0] = 1;
    if (stack) {
        native_wifi_text = static_cast<char (*)[kLine]>(IOMallocZeroData(kTextLines * kLine));
        native_wifi_note = static_cast<char (*)[kLine]>(IOMallocZeroData(kNoteLines * kLine));
        // The firmware before power-up (pudding_wifi.c:1690-1709: PBL waits for BHI only so long). The address is normally in the
        // device tree since the late probe (wuji_wifi_publish_mac); publishMac here leaves set properties alone.
        Fw fw{};
        if (!findFirmware(fw)) {
            WUJI_LOG("wuji wifi: Data firmware (amss.bin -> amss20.bin) not found under the peach firmware root in 120 s\n");
            fail(2, ENOENT); return;
        }
        native_wifi_stats[0] = 2;
        publishMac();
    }
    int err = wuji_wifi_board_link();
    if (err == ECANCELED) {wuji_wifi_board_done(0); return;}   // survey only
    if (err) {fail(16, err); return;}
    native_wifi_stats[0] = 16;
    if (!stack) {wuji_wifi_board_done(0); return;}
    wuji_wifi_ep ep{};
    err = wuji_wifi_board_endpoint(&ep);
    if (err) {fail(17, err); return;}
    gCfg = ep.cfg; gDbi = ep.dbi; gParf = ep.parf;
    native_wifi_stats[15] = gCfg[0];
    native_wifi_stats[0] = 17;
    uint32_t mib = WUJI_WIFI_DMA_MIB;
    PE_parse_boot_argn(K("wifi-dma-mib"), &mib, sizeof mib);
    wuji_wifi_arena arena{};
    err = wuji_wifi_board_dma(mib, &arena);
    if (err) {fail(18, err); return;}
    native_wifi_stats[0] = 18;
    err = wuji_wifi_board_master(1);   // only now: the endpoint's DMA has its own translation
    if (err) {fail(19, err); return;}
    native_wifi_stats[0] = 19;
    wuji_wifi_board_done(0);
    wifiStack(ep, arena);
}
bool gStarted;
}  // namespace

// A cached Data firmware file by name, for the board's own test hooks (WifiNet.cpp's join.txt).
extern "C" int sheng_wifi_file(const char *name, const uint8_t **data, size_t *size) {return pFwGet(name, data, size);}
// WifiNet.cpp (verbatim) calls the AWDL side on a power change through a weak import, which the kernel link cannot leave undefined.
// iPadOS has no AWDL interface: sheng's WifiAwdl.cpp non-macOS stub (package/WifiAwdl.cpp:592). Not weak: a weak definition becomes
// a coalesced chained-fixup bind in the native kernel, which XnuPrelink refuses ("Chained fixup imports are not supported").
extern "C" void sheng_wifi_awdl_radio_power(int) {}

// The Wi-Fi address in the device tree before launchd, as sheng's wifiThread publishes it first thing from the late probe
// (WifiProbe.cpp:1671): MobileGestaltHelper rebuilds its dropped cache at about 61 s (gestalt-cache=0) and, under vmm-present, answers
// the capability "wifi" (Settings' Wi-Fi row) from /chosen mac-address-wifi0 (official device record evb10.toml). Published from the
// stack's thread at about 94 s it came too late (apfs-126: "Could not get wifi address" until en0, the row missing all boot).
// No hardware: /chosen unique-chip-id and two device tree properties. Called from native_legacy_display_late_probe (wuji-f 0x2).
extern "C" void wuji_wifi_publish_mac(void) {
    if (!(wuji_wifi_board_flags() & WUJI_F_WIFI)) return;
    const unsigned have = publishMac();
    WUJI_LOG("wuji wifi: address published before launchd (chosen %u, wlan %u)\n", have & 1, (have >> 1) & 1);
}

// Called once from LegacyDisplayProbe.cpp's feature thread (wujiFeatureStep "wifi"). Returns at once.
extern "C" void wuji_wifi_probe(void) {
    if (!(wuji_wifi_board_flags() & WUJI_F_WIFI) || __atomic_exchange_n(&gStarted, true, __ATOMIC_ACQ_REL)) return;
    thread_t thread = nullptr;
    if (kernel_thread_start(wifiThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else native_wifi_stats[0] = (uint32_t)-7;
}
