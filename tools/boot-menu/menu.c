// SPDX-License-Identifier: BSD-2-Clause-Patent
// Optional pre-menu application for a one-shot RAM boot on TB324ZC only.
#include <Uefi.h>
#include <Protocol/GraphicsOutput.h>
#include "font.inc"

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
    for (UINTN tick=0; tick<200; ++tick) {
        if (!(tick%5)) {
            UINTN bar=scale*240;
            box((width-bar)/2 + bar*(tick/5)/40, height/2+scale*86,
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

EFI_STATUS EFIAPI MenuMain(EFI_HANDLE image, EFI_SYSTEM_TABLE *st) {
    (void)image;
    if (EFI_ERROR(st->BootServices->LocateProtocol(&graphics,NULL,(VOID **)&gop)) ||
        !gop || !gop->Mode || !gop->Mode->Info || !gop->Blt) return EFI_SUCCESS;
    width=gop->Mode->Info->HorizontalResolution;
    height=gop->Mode->Info->VerticalResolution;
    if (!((width==1600 && height==2560) || (width==2560 && height==1600)))
        return EFI_SUCCESS;
    scale=5;
    UINTN center=height/2, left=(width-scale*240)/2;
    drawn=TRUE;
    box(0,0,width,height,ink);
    text(center-104*scale,"LENOVO   /   WUJI",scale,mint);
    box(left,center-72*scale,240*scale,68*scale,mint);
    text(center-30*scale,"Default in 4 seconds",scale,ink);
    box(left,center+4*scale,240*scale,68*scale,panel);
    for (UINTN i=0; i<2; ++i)
        text(center-69*scale+i*76*scale,labels[i],scale*2,i ? white : ink);
    text(center+46*scale,"Press and release Volume +",scale,mint);
    box(left,center+86*scale,240*scale,2*scale,panel);
    // TLMM is identity-mapped as NS_DEVICE by wujiPkg/MemoryMapLib.
    if (drawn && choose(st,button)) {
        box(0,0,width,height,ink);
        text(center-10*scale,"Restarting to Android",scale,white);
        st->RuntimeServices->ResetSystem(EfiResetCold,EFI_SUCCESS,0,NULL);
    }
    return EFI_SUCCESS;
}
