// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <string.h>
#include <stdio.h>
#include "../WujiTouchCore.h"
#include "../WujiBt.h"
#include "../WujiSensorsCore.h"
#include "../WujiAudioReach.h"
#include "../BootLatencyStore.h"

// A 3 x 3 finger centred at column x, row y: the given peak, 180 around it (capped below the peak).
static void blob(int16_t *grid, int x, int y, int peak) {
    for (int r=y-1; r<=y+1; ++r)
        for (int c=x-1; c<=x+1; ++c)
            grid[r*NVT_COLUMNS+c]=(int16_t)((r==y && c==x) ? peak : (peak>180 ? 180 : peak*3/4));
}

static void touch(void) {
    struct nvt_touch_core core;
    struct nvt_contact out[NVT_SLOTS];
    int16_t grid[NVT_NODES] = {0};
    nvt_touch_reset(&core);
    assert(!nvt_touch_process(&core, grid, out, NVT_SLOTS));
    for (int i=1; i<NVT_ROWS; ++i) assert(nvt_touch_row_center(i)>nvt_touch_row_center(i-1));
    for (int i=1; i<NVT_COLUMNS; ++i) assert(nvt_touch_column_center(i)>nvt_touch_column_center(i-1));
    assert(!nvt_touch_column_center(NVT_COLUMNS) && !nvt_touch_row_center(-1));
    for (int k=0; k<2; ++k) {
        for (int y=4; y<7; ++y)
            for (int x=6; x<9; ++x)
                grid[y*NVT_COLUMNS+x+k*20]=(x==7 && y==5) ? 380 : 180;
        assert(nvt_touch_process(&core,grid,out,NVT_SLOTS)==k); // first frame debounced
        assert(nvt_touch_process(&core,grid,out,NVT_SLOTS)==k+1);
    }
    assert(out[0].tracking_id!=out[1].tracking_id);
    int first=out[0].tracking_id;
    assert(nvt_touch_process(&core,grid,out,NVT_SLOTS)==2 && out[0].tracking_id==first);
    memset(grid,0,sizeof(grid));
    assert(!nvt_touch_process(&core,grid,out,NVT_SLOTS));
    // A brief rise whose second frame has sunk below the down threshold (a hand arriving, a palm edge) is never reported; the
    // typing capture of 2026-12-18 had such one-report taps in the keyboard rows.
    struct nvt_touch_core ghost;
    nvt_touch_reset(&ghost);
    memset(grid,0,sizeof(grid));
    blob(grid,30,20,220);
    assert(!nvt_touch_process(&ghost,grid,out,NVT_SLOTS));
    blob(grid,30,20,125);
    assert(!nvt_touch_process(&ghost,grid,out,NVT_SLOTS));
    memset(grid,0,sizeof(grid));
    for (int i=0;i<4;++i) assert(!nvt_touch_process(&ghost,grid,out,NVT_SLOTS));
    // The same weak second frame followed by a third: a real (light) finger, reported from the third frame at its first position.
    nvt_touch_reset(&ghost);
    blob(grid,30,20,220);
    assert(!nvt_touch_process(&ghost,grid,out,NVT_SLOTS));
    const int x0=ghost.slots[0].x, y0=ghost.slots[0].y;
    blob(grid,30,20,125);
    assert(!nvt_touch_process(&ghost,grid,out,NVT_SLOTS));
    blob(grid,30,20,130);
    assert(!nvt_touch_process(&ghost,grid,out,NVT_SLOTS));   // under NVT_FIRM_PEAK: a fourth frame
    assert(nvt_touch_process(&ghost,grid,out,NVT_SLOTS)==1 && out[0].x==x0 && out[0].y==y0);
    assert(nvt_touch_process(&ghost,grid,out,NVT_SLOTS)==1);
    // A wide, flat rise (v7-verify-1: 18..31 nodes at 176..232 near the resting hand) is never reported while it stays so; a firm
    // fingertip is reported from its second frame.
    nvt_touch_reset(&ghost);
    memset(grid,0,sizeof(grid));
    for (int r=18; r<23; ++r) for (int c=26; c<31; ++c) grid[r*NVT_COLUMNS+c]=(r==20 && c==28) ? 210 : 170;
    for (int i=0;i<8;++i) assert(!nvt_touch_process(&ghost,grid,out,NVT_SLOTS));
    nvt_touch_reset(&ghost);
    memset(grid,0,sizeof(grid));
    blob(grid,30,20,340);
    assert(!nvt_touch_process(&ghost,grid,out,NVT_SLOTS));
    assert(nvt_touch_process(&ghost,grid,out,NVT_SLOTS)==1);
    // An unconfirmed contact that misses a frame ends unreported (no hold through the dropout).
    nvt_touch_reset(&ghost);
    memset(grid,0,sizeof(grid));
    blob(grid,10,10,220);
    blob(grid,30,20,380);
    assert(!nvt_touch_process(&ghost,grid,out,NVT_SLOTS));
    memset(grid,0,sizeof(grid));
    blob(grid,10,10,380);
    blob(grid,30,20,120);
    assert(nvt_touch_process(&ghost,grid,out,NVT_SLOTS)==1);
    memset(grid,0,sizeof(grid));
    blob(grid,10,10,380);
    assert(nvt_touch_process(&ghost,grid,out,NVT_SLOTS)==1);
    blob(grid,30,20,380);
    assert(nvt_touch_process(&ghost,grid,out,NVT_SLOTS)==1);   // a new contact there: debounced again
}

static void bluetooth(void) {
    uint32_t d, lo, hi;
    assert(!wuji_bt_clk_div(64000000,4000000,16,&d) && d==1);
    assert(!wuji_bt_clk_div(7372800,115200,32,&d) && d==2);
    assert(wuji_bt_clk_div(19200000,4000000,16,&d));
    assert(wuji_bt_clk_div(64000000,0,16,&d));
    assert(wuji_bt_clk_div(64000000,4000000,8,&d));
    wuji_bt_geni_packing(&lo,&hi);
    assert(lo==(14u|(270u<<10)) && hi==(526u|(783u<<10)));
    uint8_t seed[16]={0}, a[6], b[6];
    assert(wuji_bt_address(seed,sizeof(seed),a));
    seed[1]=42;
    assert(!wuji_bt_address(seed,sizeof(seed),a) && (a[0]&3)==2);
    assert(!wuji_bt_address(seed,sizeof(seed),b) && !memcmp(a,b,6));
    seed[2]=1;
    assert(!wuji_bt_address(seed,sizeof(seed),b) && memcmp(a,b,6));
}

static void sensors(void) {
    WsnOrientState s={0};
    assert(wsn_f32_scaled(0x3fc00000,1000)==1500);
    assert(wsn_f32_scaled(0xbf800000,1000)==-1000);
    assert(!wsn_orientation_update(&s,0,9807,0));
    assert(!wsn_orientation_update(&s,0,9807,0));
    assert(!wsn_orientation_update(&s,INT32_MAX,INT32_MIN,0));
    for (int i=0;i<2;i++) assert(!wsn_orientation_update(&s,0,9807,0));
    assert(wsn_orientation_update(&s,0,9807,0)==WSN_ORIENT_PORTRAIT);
    assert(!wsn_orientation_update(&s,0,9807,0));
    for (int i=0;i<4;i++) assert(!wsn_orientation_update(&s,6900,6900,0));
    uint8_t buf[256]={0};
    uint32_t n=wsn_build_suid_lookup(buf,sizeof(buf),42,"accel",1);
    assert(n>7 && n<=sizeof(buf) && buf[1]==42 && buf[3]==WSN_QMI_REQ);
    assert(!wsn_build_suid_lookup(buf,n-1,42,"accel",1));
    WsnSuid id={1,2};
    assert(wsn_build_stream(buf,sizeof(buf),1,&id,0x41200000)>7);
    assert(wsn_build_on_change(buf,sizeof(buf),1,&id)>7);
}

static void audio(void) {
    uint8_t data[8192]={0};
    WarFormat pcm={48000,16,2}, device={48000,32,2};
    WarI2s bus={WAR_I2S_PRIMARY,WAR_I2S_SD0,WAR_WS_INTERNAL};
    assert(wuji_gpr_spf_query(data,sizeof(data),1,2)>0);
    assert(wuji_ar_open_speaker_device(data,sizeof(data),1,2)>0);
    uint32_t n=wuji_ar_config_speaker_device(data,sizeof(data),1,2,&device,&bus);
    assert(n>0 && n<sizeof(data));
    data[n-1]=0xaa;
    assert(!wuji_ar_config_speaker_device(data,n-1,1,2,&device,&bus));
    assert(data[n-1]==0xaa);
    assert(wuji_ar_open_playback_stream(data,sizeof(data),1,2)>0);
    assert(wuji_ar_config_playback_stream(data,sizeof(data),1,2,&pcm,&device)>0);
    assert(wuji_ar_config_playback_shmem(data,sizeof(data),1,2,&pcm)>0);
    assert(!wuji_ar_open_playback_stream(data,1,1,2));
}

static void latency(void) {
    struct bl_slot slots[2]={0};
    struct bl_store ring={.slots=slots,.capacity=2};
    struct bl_record row={.pid=12}, copy;
    assert(bl_push(&ring,&row) && bl_read(&ring,1,&copy) && copy.pid==12);
    assert(bl_push(&ring,&row) && bl_push(&ring,&row));
    assert(!bl_read(&ring,1,&copy) && bl_read(&ring,3,&copy));
    slots[1].busy=1;
    assert(!bl_push(&ring,&row) && ring.dropped==1 && !bl_read(&ring,2,&copy));
}

int main(void) {
    touch();
    bluetooth();
    sensors();
    audio();
    latency();
    puts("touch, Bluetooth, sensors, audio, latency OK");
}
