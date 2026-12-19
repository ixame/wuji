#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#define FALSE 0
#define TRUE 1
static struct { uint8_t data[4096]; } wuji_ufs;
static int ufs_command_unlocked(uint8_t, const uint8_t *, unsigned, uint32_t, int, uint32_t *);
#include "slot_under_test.inc"
static struct ab_gpt disk[2];
static int writes, bad, fail, issued[8];
static int ufs_command_unlocked(uint8_t lun, const uint8_t *cmd, unsigned n, uint32_t len, int write, uint32_t *ocs) {
    assert(lun==4);
    if (cmd[0]==0) return 0;
    if (cmd[0]==0x25) {
        memcpy(wuji_ufs.data,(uint8_t[]){0,15,255,255,0,0,16,0},8);
        if (bad==1) wuji_ufs.data[1]=0;
        return 0;
    }
    assert(len==4096 && n==10 && cmd[8]==1 && cmd[7]==0);
    unsigned lba=cmd[2]*16777216u+cmd[3]*65536+cmd[4]*256+cmd[5];
    if (lba==119078 || lba==489006) {
        assert(!write);
        memset(wuji_ufs.data,0,4096);
        memcpy(wuji_ufs.data,"ANDROID!",8);
        if (lba==489006) wuji_ufs.data[40]=4;
        else if (bad!=2) memcpy(wuji_ufs.data+48,"WujiMenuA-v1",13);
        return 0;
    }
    int i=lba>5;
    assert((lba>=1 && lba<=5)||(lba>=AB_LAST-4 && lba<=AB_LAST));
    uint8_t *p=lba==(i?AB_LAST:1)?disk[i].head:disk[i].entries+(lba-(i?AB_LAST-4:2))*4096;
    if (write) {
        assert(cmd[0]==0x2a && cmd[1]==8);
        issued[writes++]=lba;
        if (writes==fail) return EIO;
        memcpy(p,wuji_ufs.data,4096);
    } else {
        assert(cmd[0]==0x28);
        memcpy(wuji_ufs.data,p,4096);
    }
    return 0;
}
static void put(uint8_t *p,uint64_t value){memcpy(p,&value,8);}
static void seal(int i) {
    uint8_t *h=disk[i].head;
    put(h+88,ab_crc(disk[i].entries,AB_TABLE));
    put(h+16,0);
    put(h+16,ab_crc(h,92));
}
static void init(int a,int b) {
    bad=fail=writes=0;
    memset(disk,0,sizeof disk);
    for (int i=0;i<2;i++){
        uint8_t *h=disk[i].head,*t=disk[i].entries;
        memcpy(h,"EFI PART",8);
        put(h+8,0x10000ull+(92ull<<32));
        put(h+24,i?AB_LAST:1); put(h+32,i?1:AB_LAST);
        put(h+40,6); put(h+48,AB_LAST-5); put(h+72,i?AB_LAST-4:2); put(h+80,128ull+(128ull<<32));
        for(int j=0;j<2;j++) {
            uint8_t *e=t+(j?53:11)*128;
            put(e,1); put(e+16,j+1);
            put(e+32,j?489006:119078); put(e+40,ab_long(e+32)+24575);
            memcpy(e+56,j?u"boot_b":u"boot_a",14); e[54]=j?b:a;
        }
        seal(i);
    }
}
int main(void){
    init(0x3a,0x4f); assert(!ab_action(1) && !writes);
    assert(ab_action(2) && ab_action(3) && !writes);
    init(0x3f,0x43); bad=1; assert(ab_action(2) && !writes);
    bad=2; assert(ab_action(2) && !writes);
    init(0x3f,3); assert(ab_action(2) && !writes);
    init(0x3f,0x43); disk[1].entries[100]^=1; assert(ab_action(2) && !writes);
    seal(1); assert(ab_action(2) && !writes);
    for(int f=1;f<=4;f++){ init(0x3f,0x43); fail=f; assert(ab_action(2) && writes==f); }
    init(0x3f,0x43); assert(!ab_action(3) && writes==4);
    assert(!ab_action(3) && writes==4);
    assert(!ab_action(2) && writes==8);
    assert(issued[0]==AB_LAST-4 && issued[1]==AB_LAST && issued[2]==2 && issued[3]==1);
    assert(disk[0].entries[11*128+54]==0xbb && disk[1].entries[53*128+54]==0x43);
    puts("PASS: probe, guards, partial I/O, acknowledgement, retirement");
}
