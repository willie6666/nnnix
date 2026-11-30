/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../../sdk/include/nngray.h"
#include "check.h"
int main(void)
{
    uint8_t guarded[NNGRAY_BYTES+2],saved[NNGRAY_BYTES];uint8_t *p=guarded+1;
    memset(guarded,0xa5,sizeof guarded);
    for (unsigned level=0;level<4;++level) {
        for (int y=0;y<64;++y) for (int x=0;x<128;++x) {
            nngray_put(p,x,y,level);
            unsigned at=(unsigned)x+(unsigned)(y/8)*128,bit=(unsigned)y&7u;
            CHECK_EQ_INT((p[at]>>bit)&1u,level&1u);
            CHECK_EQ_INT((p[NNGRAY_FRAME+at]>>bit)&1u,(level>>1)&1u);
        }
        struct nngray_run r[8];unsigned n=nngray_runs(p,r);
        CHECK_EQ_INT(n,level==1 || level==2 ? 8 : 0);
        for (unsigned i=0;i<n;++i) {CHECK_EQ_INT(r[i].offset,i*128);CHECK_EQ_INT(r[i].length,128);}
    }
    memcpy(saved,p,sizeof saved);
    nngray_put(p,-1,0,0);nngray_put(p,128,0,0);nngray_put(p,0,-1,0);nngray_put(p,0,64,0);
    CHECK_EQ_INT(memcmp(saved,p,sizeof saved),0);
    nngray_put(p,127,63,UINT32_MAX);CHECK_EQ_INT(p[1023]&128,128);CHECK_EQ_INT(p[2047]&128,128);
    memset(p,0,NNGRAY_BYTES);
    nngray_put(p,127,7,1);nngray_put(p,0,8,2);nngray_put(p,42,63,1);
    struct nngray_run r[8];CHECK_EQ_INT(nngray_runs(p,r),3);
    CHECK_EQ_INT(r[0].offset,127);CHECK_EQ_INT(r[0].length,1);
    CHECK_EQ_INT(r[1].offset,128);CHECK_EQ_INT(r[1].length,1);
    CHECK_EQ_INT(r[2].offset,7*128+42);CHECK_EQ_INT(r[2].length,1);
    CHECK_EQ_INT(guarded[0],0xa5);CHECK_EQ_INT(guarded[NNGRAY_BYTES+1],0xa5);
    return check_summary("test_nngray");
}
