// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <stdio.h>
#undef NULL
#include "menu.c"

static UINT32 pin[2];
static unsigned ticks, start, end;
static unsigned resets;
static EFI_STATUS EFIAPI locate(EFI_GUID *guid, VOID *registration, VOID **result) {
    *result=gop;
    return EFI_SUCCESS;
}
static void EFIAPI reset(EFI_RESET_TYPE type, EFI_STATUS status, UINTN n, VOID *data) {
    assert(type==EfiResetCold && status==EFI_SUCCESS && n==0 && !data);
    ++resets;
}
static EFI_STATUS EFIAPI stall(UINTN us) {
    assert(us==20000);
    ++ticks;
    pin[1] = !(ticks>=start && ticks<end);
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI fill(EFI_GRAPHICS_OUTPUT_PROTOCOL *dev, Pixel *p,
    EFI_GRAPHICS_OUTPUT_BLT_OPERATION op, UINTN sx, UINTN sy, UINTN x, UINTN y,
    UINTN w, UINTN h, UINTN delta) {
    assert(x+w<=width && y+h<=height && op==EfiBltVideoFill);
    return EFI_SUCCESS;
}
static int simulate(unsigned first, unsigned last, UINT32 ctl) {
    EFI_BOOT_SERVICES bs = {.Stall=stall};
    EFI_SYSTEM_TABLE st = {.BootServices=&bs};
    ticks=0; start=first; end=last;
    pin[0]=ctl; pin[1]=first!=0;
    drawn=TRUE;
    return choose(&st,pin);
}
int main(void) {
    EFI_GRAPHICS_OUTPUT_PROTOCOL mock = {.Blt=fill};
    gop=&mock; width=1600; height=2560; scale=5;
    assert(!simulate(300,400,0) && ticks==200);
    assert(!simulate(0,20,0));
    assert(!simulate(20,22,0));
    assert(!simulate(20,300,0));
    assert(!simulate(20,32,0x200));
    assert(!simulate(20,32,0x4));
    assert(simulate(20,32,0) && ticks==34);
    EFI_GRAPHICS_OUTPUT_MODE_INFORMATION info = {.HorizontalResolution=1600,.VerticalResolution=2560};
    EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE mode = {.Info=&info};
    mock.Mode=&mode;
    EFI_BOOT_SERVICES bs = {.Stall=stall,.LocateProtocol=locate};
    EFI_RUNTIME_SERVICES rt = {.ResetSystem=reset};
    EFI_SYSTEM_TABLE st = {.BootServices=&bs,.RuntimeServices=&rt};
    button=pin;
    ticks=0;
    assert(MenuMain(NULL,&st)==EFI_SUCCESS && resets==1);
    ticks=0; start=300;
    info.HorizontalResolution=2560; info.VerticalResolution=1600;
    assert(MenuMain(NULL,&st)==EFI_SUCCESS && ticks==200 && resets==1);
    mock.Mode=NULL; ticks=0;
    assert(MenuMain(NULL,&st)==EFI_SUCCESS && ticks==0 && resets==1);
    puts("PASS: menu timeout, held key, debounce, pin mode and press/release");
    return 0;
}
