// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <string.h>
#include "../WujiUsbDwc3.c"

int main(void) {
    struct dwc3 d = {0};
    uint8_t bytes[DWC3_RX_BYTES], out[sizeof(bytes)];
    for (unsigned i=0; i<sizeof(bytes); ++i) bytes[i]=(uint8_t)i;
    rx_push(&d, bytes, 5);
    assert(dwc3_read(&d, out, 3)==3 && !memcmp(out, bytes, 3));
    rx_push(&d, bytes, sizeof(bytes));
    assert(d.rx_overflow==2 && d.rx_used==sizeof(bytes));
    assert(dwc3_read(&d, NULL, 1)==0);
    assert(dwc3_read(&d, out, sizeof(out))==sizeof(out));
    assert(out[0]==3 && out[1]==4 && !memcmp(out+2, bytes, sizeof(out)-2));
    assert(dwc3_read(&d, out, 1)==0);
    rx_push(&d, bytes, 3);
    rx_reset(&d);
    assert(!dwc3_read(&d, out, 1));
    for (int i=0; i<16; ++i) {
        d.running=i&1; d.failed=(i>>1)&1; d.configured=(i>>2)&1; d.dtr=(i>>3)&1;
        assert(dwc3_ready(&d)==(i==13));
    }
    assert(!dwc3_ready(NULL));
    return 0;
}
