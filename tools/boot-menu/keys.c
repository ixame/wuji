// SPDX-License-Identifier: BSD-2-Clause-Patent
// WujiKeys: the TB324ZC's side keys as a UEFI console input, so UniXNU's boot menu can be driven without a keyboard.
// Volume up = SCAN_UP, volume down = SCAN_DOWN, power = SCAN_SUSPEND (the codes Qualcomm keypad drivers report and
// UniXNU's menu takes as "confirm"). Loaded by UniXNU as a [[driver]] (a boot-service driver, so it stays resident).
//
// The registers are those the kernel's buttons driver reads on this tablet (package/ButtonProbe.cpp, measured there):
// - volume up: gpio-keys on TLMM GPIO 101, active low; used only while the pin is a GPIO input (FUNC 0, OE off);
// - power and volume down: PMK8850 (SID 0) pon_hlos, peripheral 0x13, RT_STS 0x10 bit 7 power, bit 6 resin, read through the
//   version-8 SPMI arbiter's observer channel for EE 0 (core 0x0c400000, APID map +0x3000, owners 0x0c42a000, observer
//   0x0c4c0000).
// wuji's firmware maps TLMM but not the arbiter, so the driver adds the arbiter's 1 MiB as uncached MMIO through the DXE
// services (the CPU driver then maps it). If that or the arbiter check fails, only volume up is served; with neither key the
// driver does not load and the menu keeps its countdown.
// Keys pressed when the driver starts are ignored until released (volume keys held for the bootloader's own modes).
#include <PiDxe.h>
#include <Protocol/SimpleTextIn.h>
#include <Protocol/DevicePath.h>
#include <Guid/DxeServices.h>

#define BOOT_RESET_CORE_TYPES
typedef UINT8 uint8_t;
typedef UINT32 uint32_t;
#include "BootResetCore.h"

enum { KEY_UP = 1, KEY_DOWN = 2, KEY_POWER = 4, KEY_QUEUE = 16, KEY_POLL_MS = 10, KEY_MAX_FAILS = 3 };
enum { PON_PPID = 0x013, PON_RT_STS = 0x10, PON_POWER = 0x80, PON_RESIN = 0x40 };
#define SPMI_BASE 0x0c400000ull
#define SPMI_SIZE 0x00100000ull
#define SPMI_MAP (SPMI_BASE + 0x3000)
#define SPMI_OWNER 0x0c42a000ull
#define SPMI_OBS 0x0c4c0000ull
#define TLMM_GPIO101 (0x0f100000ull + 0x1000ull * 101)

// Hardware windows: physical addresses (identity-mapped); the host test points them at arrays.
static volatile UINT32 *hw_core = (volatile UINT32 *)(UINTN)SPMI_BASE, *hw_map = (volatile UINT32 *)(UINTN)SPMI_MAP,
    *hw_owner = (volatile UINT32 *)(UINTN)SPMI_OWNER, *hw_obs = (volatile UINT32 *)(UINTN)SPMI_OBS,
    *hw_gpio = (volatile UINT32 *)(UINTN)TLMM_GPIO101;

typedef struct {
    struct br_arbiter arb;
    int pon;                    // PON APID, -1: power and volume down not served
    BOOLEAN volume_up;          // GPIO 101 is a GPIO input
    unsigned fails;
    UINT32 stable, candidate;   // debounce: a level counts once two samples agree
    unsigned seen, up_ticks;
    BOOLEAN armed;              // set once no key is down
    UINT16 queue[KEY_QUEUE];
    unsigned head, tail;
} Keys;
static Keys keys;

// The arbiter's PON APID for EE 0 as the kernel driver picks it; -1 when the arbiter is not the version-8 one.
static int keys_find_pon(void) {
    UINT32 version = hw_core[0], count = hw_core[1] & 0x1fffu;
    if (version < 0x80000000u || !count || count > 8192) return -1;
    int found = -1;
    for (UINT32 i = 0; i < count; ++i) {
        UINT32 map = hw_map[i];
        if (!map || (map & 0x1fffu) != PON_PPID) continue;
        if (found < 0 || (hw_owner[i] & 7u) == 0) found = (int)i;
    }
    return found;
}

static UINT32 keys_read(Keys *k) {
    UINT32 mask = 0;
    if (k->volume_up && !(hw_gpio[1] & 1u)) mask |= KEY_UP;
    if (k->pon >= 0) {
        uint8_t rt = 0;
        if (br_read8(hw_obs, &k->arb, k->pon, PON_RT_STS, &rt)) {
            if (++k->fails >= KEY_MAX_FAILS) k->pon = -1;   // a dead channel would cost 100000 polls a tick
        } else {
            k->fails = 0;
            if (rt & PON_POWER) mask |= KEY_POWER;
            if (rt & PON_RESIN) mask |= KEY_DOWN;
        }
    }
    return mask;
}

// Delay volume-up until release so a long press confirms without moving selection.
static void enqueue(Keys *k, UINT16 scan) {
    if (k->tail - k->head < KEY_QUEUE) k->queue[k->tail++ % KEY_QUEUE] = scan;
}

static void keys_sample(Keys *k, UINT32 now) {
    if (now != k->candidate) { k->candidate = now; k->seen = 1; return; }
    if (k->seen < 2) ++k->seen;
    UINT32 down = now & ~k->stable;
    k->stable = now;
    if (!k->armed) { k->armed = !now; return; }
    if (now == KEY_UP) {
        if (k->up_ticks < 1000 / KEY_POLL_MS) ++k->up_ticks;
    } else {
        if (!now && k->up_ticks)
            enqueue(k, k->up_ticks >= 1000 / KEY_POLL_MS ? SCAN_SUSPEND : SCAN_UP);
        k->up_ticks = 0;
    }
    if (down & KEY_DOWN) enqueue(k, SCAN_DOWN);
    if (down & KEY_POWER) enqueue(k, SCAN_SUSPEND);
}

static EFI_BOOT_SERVICES *bs;
static EFI_EVENT poll_timer, exit_event;

static VOID EFIAPI keys_poll(EFI_EVENT e, VOID *ctx) { (void)e; (void)ctx; keys_sample(&keys, keys_read(&keys)); }

static EFI_STATUS EFIAPI keys_reset(EFI_SIMPLE_TEXT_INPUT_PROTOCOL *p, BOOLEAN ext) {
    (void)p; (void)ext;
    EFI_TPL old = bs->RaiseTPL(TPL_NOTIFY);
    keys.head = keys.tail;
    keys.up_ticks = 0;
    keys.armed = FALSE;
    bs->RestoreTPL(old);
    return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI keys_read_stroke(EFI_SIMPLE_TEXT_INPUT_PROTOCOL *p, EFI_INPUT_KEY *key) {
    (void)p;
    EFI_TPL old = bs->RaiseTPL(TPL_NOTIFY);
    EFI_STATUS st = EFI_NOT_READY;
    if (keys.head != keys.tail) {
        key->ScanCode = keys.queue[keys.head++ % KEY_QUEUE];
        key->UnicodeChar = 0;
        st = EFI_SUCCESS;
    }
    bs->RestoreTPL(old);
    return st;
}

static EFI_SIMPLE_TEXT_INPUT_PROTOCOL text_in = {keys_reset, keys_read_stroke, NULL};

static VOID EFIAPI keys_wait(EFI_EVENT e, VOID *ctx) {
    (void)ctx;
    if (keys.head != keys.tail) bs->SignalEvent(e);
}

static VOID EFIAPI keys_exit(EFI_EVENT e, VOID *ctx) { (void)e; (void)ctx; bs->SetTimer(poll_timer, TimerCancel, 0); }

static struct {
    VENDOR_DEVICE_PATH vendor;
    EFI_DEVICE_PATH_PROTOCOL end;
} __attribute__((packed)) keys_path = {
    {{HARDWARE_DEVICE_PATH, HW_VENDOR_DP, {sizeof(VENDOR_DEVICE_PATH), 0}},
     {0x8f3c1d52, 0x6a0e, 0x4b8f, {0x9d, 0x21, 0x57, 0x55, 0x4a, 0x49, 0x4b, 0x01}}},   // "WUJIK"
    {END_DEVICE_PATH_TYPE, END_ENTIRE_DEVICE_PATH_SUBTYPE, {sizeof(EFI_DEVICE_PATH_PROTOCOL), 0}}};

// The arbiter window as uncached MMIO, unless the firmware already has something else there.
static BOOLEAN map_spmi(EFI_SYSTEM_TABLE *st) {
    static EFI_GUID dxe_guid = DXE_SERVICES_TABLE_GUID;
    DXE_SERVICES *ds = NULL;
    for (UINTN i = 0; i < st->NumberOfTableEntries; ++i) {
        const UINT8 *a = (const UINT8 *)&st->ConfigurationTable[i].VendorGuid, *b = (const UINT8 *)&dxe_guid;
        UINTN n = 0;
        while (n < sizeof(EFI_GUID) && a[n] == b[n]) ++n;
        if (n == sizeof(EFI_GUID)) ds = st->ConfigurationTable[i].VendorTable;
    }
    EFI_GCD_MEMORY_SPACE_DESCRIPTOR d;
    if (!ds || EFI_ERROR(ds->GetMemorySpaceDescriptor(SPMI_BASE, &d))) return FALSE;
    if (d.GcdMemoryType == EfiGcdMemoryTypeNonExistent) {
        if (d.BaseAddress + d.Length < SPMI_BASE + SPMI_SIZE ||
            EFI_ERROR(ds->AddMemorySpace(EfiGcdMemoryTypeMemoryMappedIo, SPMI_BASE, SPMI_SIZE, EFI_MEMORY_UC)))
            return FALSE;
    } else if (d.GcdMemoryType != EfiGcdMemoryTypeMemoryMappedIo || d.BaseAddress + d.Length < SPMI_BASE + SPMI_SIZE) {
        return FALSE;
    }
    return !EFI_ERROR(ds->SetMemorySpaceAttributes(SPMI_BASE, SPMI_SIZE, EFI_MEMORY_UC));
}

EFI_STATUS EFIAPI KeysMain(EFI_HANDLE image, EFI_SYSTEM_TABLE *st) {
    (void)image;
    static EFI_GUID path_guid = EFI_DEVICE_PATH_PROTOCOL_GUID, text_guid = EFI_SIMPLE_TEXT_INPUT_PROTOCOL_GUID;
    bs = st->BootServices;
    UINT32 ctl = hw_gpio[0];
    keys.volume_up = !(ctl & 0x3cu) && !(ctl & 0x200u);
    keys.pon = map_spmi(st) ? keys_find_pon() : -1;
    if (keys.pon >= 0) {
        uint8_t rt;
        if (br_read8(hw_obs, &keys.arb, keys.pon, PON_RT_STS, &rt)) keys.pon = -1;
    }
    if (!keys.volume_up && keys.pon < 0) return EFI_UNSUPPORTED;
    keys.candidate = ~0u;
    EFI_HANDLE handle = NULL;
    text_in.WaitForKey = poll_timer = exit_event = NULL;
    if (EFI_ERROR(bs->CreateEvent(EVT_NOTIFY_WAIT, TPL_NOTIFY, keys_wait, NULL, &text_in.WaitForKey)) ||
        EFI_ERROR(bs->CreateEvent(EVT_TIMER | EVT_NOTIFY_SIGNAL, TPL_NOTIFY, keys_poll, NULL, &poll_timer)) ||
        EFI_ERROR(bs->CreateEvent(EVT_SIGNAL_EXIT_BOOT_SERVICES, TPL_NOTIFY, keys_exit, NULL, &exit_event)) ||
        EFI_ERROR(bs->SetTimer(poll_timer, TimerPeriodic, KEY_POLL_MS * 10000)) ||
        EFI_ERROR(bs->InstallMultipleProtocolInterfaces(&handle, &path_guid, &keys_path, &text_guid, &text_in,
                                                        NULL))) {
        // The driver is unloaded on an error: no event of it may stay behind.
        EFI_EVENT events[3] = {text_in.WaitForKey, poll_timer, exit_event};
        for (unsigned i = 0; i < 3; ++i) if (events[i]) bs->CloseEvent(events[i]);
        return EFI_OUT_OF_RESOURCES;
    }
    // UniXNU waits on the current system table. A newly installed protocol
    // is not necessarily picked up by ConSplitter after BDS has finished.
    EFI_HANDLE old_handle = st->ConsoleInHandle;
    EFI_SIMPLE_TEXT_INPUT_PROTOCOL *old_input = st->ConIn;
    UINT32 old_crc = st->Hdr.CRC32;
    st->ConsoleInHandle = handle;
    st->ConIn = &text_in;
    st->Hdr.CRC32 = 0;
    UINT32 crc;
    if (EFI_ERROR(bs->CalculateCrc32(st, st->Hdr.HeaderSize, &crc))) {
        st->ConsoleInHandle = old_handle;
        st->ConIn = old_input;
        st->Hdr.CRC32 = old_crc;
        // Stay resident while the protocol and events reference this image.
    } else {
        st->Hdr.CRC32 = crc;
    }
    return EFI_SUCCESS;
}
