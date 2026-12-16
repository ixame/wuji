/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GCC UART18 (wrapper 3 SE5) RCG sequence from gcc-kaanapali.c / clk-rcg2.c at the SM8850 Linux pin
 * (Xlie-Electronic-Customs/linux 0eca928). The body is UniXNU-sm8550-common kits/Sm8550Platform/Sm8550GeniUart.c
 * (2dc650c) sm8550_geni_uart14_source; only the root differs:
 * - gcc_qupv3_wrap3_s5_clk_src: cmd_rcgr 0xa8640, mnd_width 16, hid_width 5, gcc_parent_map_0 (P_BI_TCXO 0,
 *   P_GCC_GPLL0_OUT_MAIN 1, P_GCC_GPLL0_OUT_EVEN 6); gcc_gpll0_out_even = GPLL0 / 2 (post_div_table 0x1 -> 2).
 * - ftbl_gcc_qupv3_wrap3_s5_clk_src: F(7372800, GPLL0_OUT_EVEN, 1, 384, 15625), F(48000000, .., 1, 4, 25),
 *   F(51200000, .., 1, 64, 375), F(64000000, .., 1, 16, 75): the same M/N as SM8550's table.
 * wuji's UEFI ClockDxe has the same domain (CMD_RCGR 0x98640 in its -0x10000 numbering). apfs-107/110 read the RCG with
 * DFS off (+0x14 = 0x8020) and CFG 0x100000 (XO, HW_CLK_CONTROL): the DFS-level picker found no 115200 rate, so the root is
 * programmed in manual mode, as on SM8550. */
#include "Sm8850GeniUart.h"
#ifdef KERNEL
#include <sys/errno.h>
#else
#include <errno.h>
#endif
int sm8850_geni_uart18_source(const struct sm8850_geni_clock_io *io,uint32_t baud,uint32_t *hz) {
    if(!io || !io->read || !io->write || !io->delay_us || !hz)return -EINVAL;
    uint32_t m,n,rate;
    switch(baud) {
        case 115200:m=384;n=15625;rate=7372800;break;
        case 3000000:m=4;n=25;rate=48000000;break;
        case 3200000:m=64;n=375;rate=51200000;break;
        case 4000000:m=16;n=75;rate=64000000;break;
        default:return -EINVAL;
    }
    const uint32_t root=0xa8640;
    /* This SE is exclusive to UART18 (Bluetooth); manual RCG mode owns its source. */
    uint32_t dfs=io->read(io->context,root+0x14);
    io->write(io->context,root+0x14,dfs&~1u);
    if(io->read(io->context,root+0x14)&1u)return -EIO;
    io->write(io->context,root+8,(io->read(io->context,root+8)&~0xffffu)|m);
    io->write(io->context,root+12,(io->read(io->context,root+12)&~0xffffu)|(~(n-m)&0xffffu));
    io->write(io->context,root+16,(io->read(io->context,root+16)&~0xffffu)|(~n&0xffffu));
    uint32_t cfg=io->read(io->context,root+4);
    cfg=(cfg&~(0x1fu|0x700u|0x3000u|0x100000u))|1u|(6u<<8)|(2u<<12);
    io->write(io->context,root+4,cfg);
    io->write(io->context,root,io->read(io->context,root)|1u);
    for(unsigned i=0;i<1000;i++) {
        if(!(io->read(io->context,root)&1u)){*hz=rate;return 0;}
        io->delay_us(io->context,1);
    }
    return -ETIMEDOUT;
}
