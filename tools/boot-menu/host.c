// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <stdio.h>
#include <string.h>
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

// v2: a userdata partition with a BCB at block 3.
static UINT8 disk[16][4096];
static unsigned writes;
static EFI_BLOCK_IO_MEDIA media = {.MediaId=7,.BlockSize=4096,.LastBlock=15,.LogicalPartition=TRUE};
static EFI_STATUS EFIAPI dread(EFI_BLOCK_IO_PROTOCOL *b, UINT32 id, EFI_LBA lba, UINTN n, VOID *buf) {
    assert(id==7 && n==4096 && lba<16); memcpy(buf,disk[lba],n); return EFI_SUCCESS; }
static EFI_STATUS EFIAPI dwrite(EFI_BLOCK_IO_PROTOCOL *b, UINT32 id, EFI_LBA lba, UINTN n, VOID *buf) {
    assert(id==7 && n==4096 && (media.LogicalPartition ? lba==3 : (lba==1 || lba==2 || lba==14 || lba==15)));
    memcpy(disk[lba],buf,n); ++writes; return EFI_SUCCESS; }
static EFI_BLOCK_IO_PROTOCOL bio = {.Media=&media,.ReadBlocks=dread,.WriteBlocks=dwrite};
static EFI_PARTITION_INFO_PROTOCOL pinfo = {.Type=PARTITION_TYPE_GPT};
static EFI_HANDLE handle = (EFI_HANDLE)1;
static EFI_STATUS EFIAPI lhb(EFI_LOCATE_SEARCH_TYPE type, EFI_GUID *g, VOID *key, UINTN *n, EFI_HANDLE **h) {
    *n=1; *h=&handle; return EFI_SUCCESS; }
static EFI_LOADED_IMAGE_PROTOCOL li;
static EFI_STATUS EFIAPI hp(EFI_HANDLE h, EFI_GUID *g, VOID **out) {
    static EFI_GUID part = EFI_PARTITION_INFO_PROTOCOL_GUID;
    static EFI_GUID loaded = EFI_LOADED_IMAGE_PROTOCOL_GUID;
    if (!memcmp(g,&loaded,sizeof(loaded))) { *out = &li; return EFI_SUCCESS; }
    *out = memcmp(g,&part,sizeof(part)) ? (VOID *)&bio : (VOID *)&pinfo; return EFI_SUCCESS; }
static EFI_STATUS EFIAPI fp(VOID *p) { return EFI_SUCCESS; }
static void put_bcb(UINT32 def, UINT32 secs, UINT32 once) {
    Bcb b = {.version=1,.default_os=def,.timeout_s=secs,.oneshot=once,.seq=5};
    memcpy(b.magic,"WUJIBCB1",8); b.crc=slot_crc32((UINT8 *)&b,60);
    memset(disk[3],0xa5,4096); memcpy(disk[3],&b,64); }
static void put64(UINT8 *p, UINT64 v) {memcpy(p,&v,8);}
static void gpt(UINT64 a, UINT64 b) {
    memset(disk,0,sizeof disk); writes=0;
    for (int h=1;h<=15;h+=14) {
        UINT8 *header=disk[h], *e=disk[h==1?2:14];
        memcpy(header,"EFI PART",8); wr32(header+12,92);
        put64(header+24,h); put64(header+32,16-h);
        put64(header+40,3); put64(header+48,13); put64(header+72,h==1?2:14);
        wr32(header+80,2); wr32(header+84,128);
        memcpy(e+56,u"boot_a",14); memcpy(e+128+56,u"boot_b",14);
        put64(e+48,a); put64(e+128+48,b);
        wr32(header+88,slot_crc32(e,256)); wr32(header+16,slot_crc32(header,92));
    }
}

static void slots(void) {
    EFI_BOOT_SERVICES bs={.LocateHandleBuffer=lhb,.HandleProtocol=hp,.FreePool=fp};
    media.LogicalPartition=FALSE; media.MediaPresent=TRUE;
    UINT64 clear=SLOT_ACTIVE|SLOT_SUCCESSFUL;
    gpt(SLOT_ACTIVE,SLOT_SUCCESSFUL);
    menu_cfg.installed=0;
    assert(change_slot(&bs,SLOT_UNBOOTABLE,clear) && !writes);
    menu_cfg.installed=1;
    assert(!change_slot(&bs,SLOT_UNBOOTABLE,clear) && !writes);
    menu_cfg.installed=2;
    disk[14][40]^=1;
    assert(!change_slot(&bs,SLOT_UNBOOTABLE,clear) && !writes);
    gpt(SLOT_ACTIVE,0);
    assert(!change_slot(&bs,SLOT_UNBOOTABLE,clear) && !writes);
    gpt(SLOT_ACTIVE,SLOT_SUCCESSFUL);
    UINT8 peer[128]; memcpy(peer,disk[2]+128,128);
    assert(change_slot(&bs,SLOT_SUCCESSFUL,0) && writes==4);
    assert(change_slot(&bs,SLOT_SUCCESSFUL,0) && writes==4);
    assert(change_slot(&bs,SLOT_UNBOOTABLE,clear) && writes==8);
    assert(rd64(disk[2]+48)==SLOT_UNBOOTABLE && !memcmp(disk[2],disk[14],4096));
    assert(!memcmp(peer,disk[2]+128,128));
    gpt(SLOT_SUCCESSFUL,SLOT_ACTIVE);
    menu_cfg.installed=1;
    assert(change_slot(&bs,SLOT_UNBOOTABLE,clear) && writes==4);
    assert(rd64(disk[2]+48)==SLOT_SUCCESSFUL && rd64(disk[2]+176)==SLOT_UNBOOTABLE);
    puts("PASS: A/B selection, RAM boot, fallback validity, GPT integrity and peer preservation");
}
int main(void) {
    menu_cfg.own_ui = 1;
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

    // v2 BCB: a one-shot Android choice is used once (cleared and written first) and restarts without the menu.
    const char *name = "userdata";
    for (int i=0; name[i]; ++i) pinfo.Info.Gpt.PartitionName[i]=name[i];
    bs.LocateHandleBuffer=lhb; bs.HandleProtocol=hp; bs.FreePool=fp;
    mock.Mode=&mode; info.HorizontalResolution=1600; info.VerticalResolution=2560;
    menu_cfg.bcb_block=3;
    put_bcb(OS_IPADOS,4,OS_ANDROID); ticks=0; writes=0;
    assert(MenuMain(NULL,&st)==EFI_SUCCESS && resets==2 && writes==1 && ticks==0);
    Bcb *b=(Bcb *)disk[3];
    assert(bcb_valid(b) && b->oneshot==0 && b->seq==6 && disk[3][64]==0xa5);
    // Default Android, 2 s, nobody presses: Android.
    put_bcb(OS_ANDROID,2,0); ticks=0; writes=0; start=300;
    assert(MenuMain(NULL,&st)==EFI_SUCCESS && resets==3 && writes==0 && ticks==100);
    // Default Android, the key pressed: iPadOS.
    put_bcb(OS_ANDROID,2,0); ticks=0; start=20; end=32;
    assert(MenuMain(NULL,&st)==EFI_SUCCESS && resets==3);
    // One-shot iPadOS with default Android: iPadOS once, then the default again.
    put_bcb(OS_ANDROID,2,OS_IPADOS); ticks=0; start=300; menu_ticks=200;
    assert(MenuMain(NULL,&st)==EFI_SUCCESS && resets==3 && ticks==0 && ((Bcb *)disk[3])->oneshot==0);
    // A damaged BCB is ignored (defaults: iPadOS after 4 s) and never written.
    put_bcb(OS_ANDROID,2,OS_ANDROID); disk[3][61]^=1; ticks=0; writes=0; menu_ticks=200;
    assert(MenuMain(NULL,&st)==EFI_SUCCESS && resets==3 && writes==0 && ticks==200);
    // Timeout 0: no menu, the default at once.
    put_bcb(OS_IPADOS,0,0); ticks=0;
    assert(MenuMain(NULL,&st)==EFI_SUCCESS && resets==3 && ticks==0);
    // A userdata of another block size is not used.
    media.BlockSize=512; put_bcb(OS_ANDROID,0,OS_ANDROID); ticks=0; menu_ticks=200; writes=0; start=300;
    assert(MenuMain(NULL,&st)==EFI_SUCCESS && resets==3 && writes==0);
    media.BlockSize=4096;
    // UniXNU's menu in use (own_ui 0): the driver draws nothing; it acts only on a one-shot Android choice.
    menu_cfg.own_ui=0; menu_ticks=200;
    put_bcb(OS_ANDROID,2,0); ticks=0; writes=0; start=20; end=32;
    assert(MenuMain(NULL,&st)==EFI_SUCCESS && resets==3 && ticks==0 && writes==0);
    put_bcb(OS_IPADOS,2,OS_ANDROID); ticks=0;
    assert(MenuMain(NULL,&st)==EFI_SUCCESS && resets==4 && ticks==0 && writes==1);
    // The "Android" entry: load options "android" restart at once (other options: the driver path).
    static CHAR16 opt[] = u"android", other[] = u"androix";
    li.LoadOptions=opt; li.LoadOptionsSize=sizeof(opt); writes=0;
    assert(MenuMain(handle,&st)==EFI_ABORTED && resets==5 && writes==0);
    li.LoadOptions=other; li.LoadOptionsSize=sizeof(other); put_bcb(OS_IPADOS,2,0);
    assert(MenuMain(handle,&st)==EFI_SUCCESS && resets==5);
    li.LoadOptions=opt; li.LoadOptionsSize=4;
    assert(MenuMain(handle,&st)==EFI_SUCCESS && resets==5);
    puts("PASS: UniXNU-menu mode, Android entry");
    slots();
    puts("PASS: menu timeout, held key, debounce, pin mode and press/release; BCB one-shot, default, timeout, damaged block, block size");
    return 0;
}
