// SPDX-License-Identifier: BSD-2-Clause-Patent
// Boot menu for TB324ZC: iPadOS or Android, before UniXNU loads the kernel.
// v2: a boot control block (BCB) in a pinned file of userdata keeps the default OS, the timeout and a one-shot choice that
// Android (tools/boot-menu/wuji-next.sh) or iPadOS sets before restarting. An image installed on boot_b
// (build.py --installed) switches to Android through boot_b's GPT slot flags (slot.inc, from ios-hyper, APSL-2.0); a RAM
// boot (fastboot boot) only restarts, and the bootloader starts the active Android slot.
#include <Uefi.h>
#include <Protocol/GraphicsOutput.h>
#include <Protocol/BlockIo.h>
#include <Protocol/PartitionInfo.h>
#include <Protocol/LoadedImage.h>
#include "font.inc"
#include "slot.inc"

// Set by build.py in the built application (found by its magic): the BCB's userdata-relative 4 KiB block (0: none),
// whether this image is installed on boot_b, and whether this application draws its own two-choice screen (own_ui) or
// UniXNU's menu is used (its "Android" entry starts this application with the load option "android"). The magic is unique
// in the file.
static volatile struct { char magic[16]; UINT64 bcb_block; UINT32 installed; UINT32 own_ui; } menu_cfg = {
    "WUJIMENUCFG-v2", 0, 0, 0 };

// The BCB: one 4 KiB block, only the first 64 bytes used; CRC-32 (GPT's) of bytes 0..59 at 60. Anything else in the block
// is ignored; an invalid block means the defaults (iPadOS, 4 s) and is never written over.
enum { OS_IPADOS = 1, OS_ANDROID = 2 };
typedef struct { char magic[8]; UINT32 version, default_os, timeout_s, oneshot; UINT64 seq; UINT8 reserved[28]; UINT32 crc; } Bcb;
_Static_assert(sizeof(Bcb) == 64, "BCB layout");
static UINT8 bcb_buf[4096] __attribute__((aligned(4096)));
static UINTN menu_ticks = 200;          // 20 ms each

typedef EFI_GRAPHICS_OUTPUT_BLT_PIXEL Pixel;
static EFI_GUID graphics = EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID;
static EFI_GRAPHICS_OUTPUT_PROTOCOL *gop;
static UINTN width, height, scale;
static const Pixel ink = {33,23,15,0}, panel = {54,40,26,0},
                   white = {253,250,244,0}, mint = {190,232,102,0};
static BOOLEAN drawn;
static volatile UINT32 *button = (volatile UINT32 *)(UINTN)0x0f165000;
static const char *const labels[] = {"iPadOS", "Android"};

static void box(UINTN x, UINTN y, UINTN w, UINTN h, Pixel color) {
    if (drawn && EFI_ERROR(gop->Blt(gop, &color, EfiBltVideoFill, 0, 0, x, y, w, h, 0)))
        drawn = FALSE;
}

static void text(UINTN y, const char *s, UINTN zoom, Pixel color) {
    UINTN n = 0;
    while (s[n]) ++n;
    UINTN dx = (width - n*8*zoom)/2;
    for (; *s; ++s, dx += 8*zoom) {
        const UINT8 *glyph = gCaFontGlyphs[*s-32];
        for (UINTN row=0; row<19; ++row)
            for (UINTN col=0; col<8; ++col)
                if (glyph[row] & (128u >> col))
                    box(dx+col*zoom, y+row*zoom, zoom, zoom, color);
    }
}

// Read the same active-low input as package/ButtonProbe.cpp. Never mux a pin.
// Only a deliberate press followed by release requests the stock Android boot.
static BOOLEAN choose(EFI_SYSTEM_TABLE *st, volatile UINT32 *gpio) {
    UINTN pressed=0, released=0;
    BOOLEAN armed=FALSE;
    for (UINTN tick=0; tick<menu_ticks; ++tick) {
        if (!(tick%5)) {
            UINTN bar=scale*240;
            box((width-bar)/2 + bar*tick/menu_ticks, height/2+scale*86,
                scale*6, scale*2, mint);
        }
        if (!drawn) return FALSE;
        if (st->ConIn) {
            EFI_INPUT_KEY key;
            if (!EFI_ERROR(st->ConIn->ReadKeyStroke(st->ConIn,&key))) {
                if (key.UnicodeChar=='1' || key.UnicodeChar=='\r') return FALSE;
                if (key.UnicodeChar=='2') return TRUE;
            }
        }
        if (!(gpio[0] & 0x23cu)) {
            if (gpio[1] & 1u) {
                if (pressed>=4 && ++released>=3) return TRUE;
                if (pressed<4) { armed=TRUE; pressed=0; }
            } else if (armed) {
                ++pressed;
                released=0;
            }
        } else {
            armed=FALSE;
            pressed=released=0;
        }
        if (EFI_ERROR(st->BootServices->Stall(20000))) return FALSE;
    }
    return FALSE;
}

static BOOLEAN bcb_valid(const Bcb *b) {
    return slot_same(b->magic, "WUJIBCB1", 8) && b->version == 1 && slot_crc32((const UINT8 *)b, 60) == b->crc &&
        (b->default_os == OS_IPADOS || b->default_os == OS_ANDROID) && b->timeout_s <= 30 && b->oneshot <= OS_ANDROID;
}

// userdata's own block device (partition-relative blocks, as the pinned files' extents are given).
static EFI_BLOCK_IO_PROTOCOL *userdata(EFI_BOOT_SERVICES *bs) {
    static EFI_GUID part = EFI_PARTITION_INFO_PROTOCOL_GUID;
    static EFI_GUID blk = EFI_BLOCK_IO_PROTOCOL_GUID;
    EFI_HANDLE *handles;
    UINTN count;
    EFI_BLOCK_IO_PROTOCOL *found = NULL;
    if (EFI_ERROR(bs->LocateHandleBuffer(ByProtocol, &part, NULL, &count, &handles))) return NULL;
    for (UINTN i = 0; i < count; i++) {
        EFI_PARTITION_INFO_PROTOCOL *info;
        EFI_BLOCK_IO_PROTOCOL *bio;
        if (EFI_ERROR(bs->HandleProtocol(handles[i], &part, (VOID **)&info)) || info->Type != PARTITION_TYPE_GPT ||
            EFI_ERROR(bs->HandleProtocol(handles[i], &blk, (VOID **)&bio)))
            continue;
        static const char want[] = "userdata";
        UINTN k = 0;
        while (k < sizeof(want) && info->Info.Gpt.PartitionName[k] == (CHAR16)want[k]) ++k;
        if (k == sizeof(want)) {
            if (found) { found = NULL; break; }     // two of them: use none
            found = bio;
        }
    }
    bs->FreePool(handles);
    return found && found->Media->BlockSize == 4096 && menu_cfg.bcb_block <= found->Media->LastBlock ? found : NULL;
}

// The next OS from the BCB: its one-shot choice (cleared first, so it is used once) or 0 for the menu with its default.
static UINT32 bcb_next(EFI_BOOT_SERVICES *bs, UINT32 *default_os) {
    if (!menu_cfg.bcb_block) return 0;
    EFI_BLOCK_IO_PROTOCOL *bio = userdata(bs);
    Bcb *b = (Bcb *)bcb_buf;
    if (!bio || EFI_ERROR(bio->ReadBlocks(bio, bio->Media->MediaId, menu_cfg.bcb_block, 4096, bcb_buf)) || !bcb_valid(b))
        return 0;
    *default_os = b->default_os;
    menu_ticks = b->timeout_s * 50;
    UINT32 next = b->oneshot;
    if (next) {
        b->oneshot = 0;
        b->seq++;
        b->crc = slot_crc32(bcb_buf, 60);
        if (EFI_ERROR(bio->WriteBlocks(bio, bio->Media->MediaId, menu_cfg.bcb_block, 4096, bcb_buf))) return 0;
        if (bio->FlushBlocks) bio->FlushBlocks(bio);
    }
    return next;
}

static void say(const char *s) {
    box(0,0,width,height,ink);
    text(height/2-10*scale,s,scale,white);
}

// Android: an installed image makes boot_b unbootable (the bootloader then starts slot a; Android's boot control makes b
// active again, tools/boot-menu/wuji-android-service.sh); a RAM boot just restarts. If the flags cannot be written, iPadOS
// boots instead of a restart that would come back here.
static BOOLEAN to_android(EFI_SYSTEM_TABLE *st) {
    if (menu_cfg.installed && !slot_flags(st->BootServices, "boot_b", SLOT_UNBOOTABLE, SLOT_ACTIVE | SLOT_SUCCESSFUL)) {
        say("Slot switch failed: starting iPadOS");
        st->BootServices->Stall(2000000);
        return FALSE;
    }
    say("Restarting to Android");
    st->RuntimeServices->ResetSystem(EfiResetCold,EFI_SUCCESS,0,NULL);
    return TRUE;
}

// Started by UniXNU's "Android" entry: its load options are the UTF-16 string "android".
static BOOLEAN android_entry(EFI_HANDLE image, EFI_BOOT_SERVICES *bs) {
    static EFI_GUID loaded = EFI_LOADED_IMAGE_PROTOCOL_GUID;
    EFI_LOADED_IMAGE_PROTOCOL *li;
    if (!image || EFI_ERROR(bs->HandleProtocol(image, &loaded, (VOID **)&li)) || !li->LoadOptions) return FALSE;
    static const char want[] = "android";
    const CHAR16 *o = li->LoadOptions;
    if (li->LoadOptionsSize < sizeof(want) * sizeof(CHAR16)) return FALSE;
    for (UINTN i = 0; i < sizeof(want); ++i) if (o[i] != (CHAR16)want[i]) return FALSE;
    return TRUE;
}

static BOOLEAN find_screen(EFI_SYSTEM_TABLE *st) {
    BOOLEAN screen = !EFI_ERROR(st->BootServices->LocateProtocol(&graphics,NULL,(VOID **)&gop)) &&
        gop && gop->Mode && gop->Mode->Info && gop->Blt;
    if (screen) {
        width=gop->Mode->Info->HorizontalResolution;
        height=gop->Mode->Info->VerticalResolution;
        screen = (width==1600 && height==2560) || (width==2560 && height==1600);
    }
    scale=5;
    return drawn = screen;
}

EFI_STATUS EFIAPI MenuMain(EFI_HANDLE image, EFI_SYSTEM_TABLE *st) {
    if (android_entry(image, st->BootServices)) {
        find_screen(st);
        to_android(st);
        return EFI_ABORTED;    // the slot could not be switched: back to UniXNU's menu
    }
    UINT32 default_os = OS_IPADOS;
    UINT32 next = bcb_next(st->BootServices, &default_os);
    if (!menu_cfg.own_ui) {
        // UniXNU's menu follows; only a one-shot Android choice is acted on here.
        if (next == OS_ANDROID) { find_screen(st); to_android(st); }
        if (menu_cfg.installed) slot_flags(st->BootServices, "boot_b", SLOT_SUCCESSFUL, 0);
        return EFI_SUCCESS;
    }
    if (!next && find_screen(st) && menu_ticks) {
        UINTN center=height/2, left=(width-scale*240)/2;
        const char *first = labels[default_os == OS_ANDROID], *second = labels[default_os != OS_ANDROID];
        box(0,0,width,height,ink);
        text(center-104*scale,"LENOVO   /   WUJI",scale,mint);
        box(left,center-72*scale,240*scale,68*scale,mint);
        text(center-30*scale,"Default",scale,ink);
        box(left,center+4*scale,240*scale,68*scale,panel);
        text(center-69*scale,first,scale*2,ink);
        text(center+7*scale,second,scale*2,white);
        text(center+46*scale,"Press and release Volume +",scale,mint);
        box(left,center+86*scale,240*scale,2*scale,panel);
        // TLMM is identity-mapped as NS_DEVICE by wujiPkg/MemoryMapLib.
        BOOLEAN other = drawn && choose(st,button);
        next = other ? (default_os == OS_ANDROID ? OS_IPADOS : OS_ANDROID) : default_os;
    }
    if (!next) next = default_os;
    if (next == OS_ANDROID && to_android(st)) return EFI_SUCCESS;
    if (menu_cfg.installed) slot_flags(st->BootServices, "boot_b", SLOT_SUCCESSFUL, 0);
    return EFI_SUCCESS;
}
