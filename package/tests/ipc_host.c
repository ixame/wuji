// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <string.h>
#include "../QcomGlink.h"
#include "../QcomSmem.h"

static void smem(void) {
    uint32_t mem[0x3000/4]={0};
    QcomSmem s={(uint8_t *)mem,sizeof(mem)};
    QcomSmemPartition p;
    assert(qcom_smem_partition(&s,0,2,&p)==QcomSmemNoTable);
    uint32_t *toc=mem+0x2000/4, *part=mem+0x1000/4;
    toc[0]=0x434f5424; toc[1]=1; toc[2]=1;
    toc[8]=4096; toc[9]=4096; toc[11]=2<<16; toc[12]=64;
    part[0]=0x54525024; part[1]=2<<16; part[2]=4096; part[3]=32; part[4]=4096;
    assert(qcom_smem_partition(&s,0,3,&p)==QcomSmemNoPartition);
    toc[12]=63;
    assert(qcom_smem_partition(&s,0,2,&p)==QcomSmemBadPartition);
    toc[12]=64;
    assert(!qcom_smem_partition(&s,2,0,&p));
    uint32_t at, size;
    assert(qcom_smem_find(&s,&p,7,&at,&size)==QcomSmemMissing);
    assert(!qcom_smem_alloc(&s,&p,7,11));
    assert(part[3]==64 && !qcom_smem_find(&s,&p,7,&at,&size));
    assert(at==4096+48 && size==11);
    assert(qcom_smem_alloc(&s,&p,7,11)==QcomSmemExists);
    assert(qcom_smem_alloc(&s,&p,8,4096)==QcomSmemNoSpace && part[3]==64);
    part[8]=0;
    assert(qcom_smem_find(&s,&p,7,&at,&size)==QcomSmemCorrupt);
}

static void receive(void *ctx, QcomGlinkChannel *ch, const uint8_t *data, uint32_t n) {
    assert(ch->up && n==5 && !memcmp(data,"hello",5));
    ++*(int *)ctx;
}

static void glink(void) {
    uint8_t ab[256]={0}, ba[256]={0}, aBuf[64], bBuf[64];
    uint32_t h=8,t=248,x=0,y=0;
    QcomGlinkFifo tx={&h,&t,ab,sizeof(ab)}, rx={&x,&y,ba,sizeof(ba)};
    assert(qcom_glink_rx_avail(&tx)==16 && qcom_glink_tx_avail(&tx)==216);
    h=256;
    assert(!qcom_glink_rx_avail(&tx) && !qcom_glink_tx_avail(&tx));
    h=t=0;
    QcomGlink a,b;
    qcom_glink_init(&a,tx,rx,NULL,NULL);
    qcom_glink_init(&b,rx,tx,NULL,NULL);
    int received=0;
    QcomGlinkClient client={.receive=receive};
    QcomGlinkChannel *sender=qcom_glink_channel(&a,"audio",32,2,aBuf,&client,&received,1);
    QcomGlinkChannel *peer=qcom_glink_channel(&b,"audio",32,2,bBuf,&client,&received,0);
    assert(sender && peer && !peer->up);
    assert(qcom_glink_send(&a,sender,"hello",5)==QcomGlinkNotOpen);
    for(int i=0;i<8;i++) {
        qcom_glink_poll(&a);
        qcom_glink_poll(&b);
    }
    assert(sender->up && peer->up);
    for(int i=1;i<=32;i++) {
        assert(!qcom_glink_send(&a,sender,"hello",5));
        qcom_glink_poll(&b);
        qcom_glink_poll(&a);
        assert(received==i);
    }
}

int main(void) { smem(); glink(); return 0; }
