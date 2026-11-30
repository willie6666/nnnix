/* SPDX-License-Identifier: GPL-3.0-or-later */
#define main grayfreq_main
#include "../../sdk/examples/grayfreq.c"
#undef main
#include "../../drivers/font3x5.h"
#include "check.h"
static const struct nn_lib library={.font3x5=font3x5};
const struct nn_lib *__nn_lib=&library;
static uint8_t memory[1024];
static unsigned pos,writes,short_at;
intptr_t host_syscall(int n,intptr_t a,intptr_t b,intptr_t c)
{
    CHECK_EQ_INT(a,7);
    if (n==SYS_LSEEK) {CHECK_EQ_INT(c,SEEK_SET);CHECK(b>=0 && b<1024);pos=(unsigned)b;return b;}
    CHECK_EQ_INT(n,SYS_WRITE);
    if (++writes==short_at) return c-1;
    CHECK(pos+(unsigned)c<=1024);memcpy(memory+pos,(const void *)b,(unsigned)c);pos+=(unsigned)c;return c;
}
int main(void)
{
    uint8_t guarded[NNGRAY_BYTES+2],*p=guarded+1;
    guarded[0]=guarded[NNGRAY_BYTES+1]=0xa5;
    struct setting c={8333,44,1};scene(p,&c);
    for (unsigned y=17;y<64;++y) for (unsigned x=0;x<128;++x) {
        unsigned level=x/32,at=x+(y/8)*128,bit=y%8;
        CHECK_EQ_INT((p[at]>>bit)&1u,level&1u);
        CHECK_EQ_INT((p[1024+at]>>bit)&1u,(level>>1)&1u);
    }
    struct nngray_run r[8];unsigned n=nngray_runs(p,r);
    CHECK_EQ_INT(n,6);
    for (unsigned i=0;i<n;++i) {CHECK_EQ_INT(r[i].offset,(i+2)*128+32);CHECK_EQ_INT(r[i].length,64);}
    memcpy(memory,p,1024);
    CHECK_EQ_INT(send(7,p+1024,r,n),0);CHECK_EQ_INT(memcmp(memory,p+1024,1024),0);
    CHECK_EQ_INT(send(7,p,r,n),0);CHECK_EQ_INT(memcmp(memory,p,1024),0);
    writes=0;short_at=3;CHECK_EQ_INT(send(7,p+1024,r,n),SYS_EIO);CHECK_EQ_INT(writes,3);
    CHECK(valid(&c,2660));c.period=5000;CHECK(!valid(&c,2660));
    c.period=16666;CHECK(valid(&c,5660));c.period=12500;CHECK(!valid(&c,5660));
    c.duty=50;CHECK(!valid(&c,0));c.duty=0;CHECK(!valid(&c,0));
    CHECK_EQ_INT(next_rate(25000),1);CHECK_EQ_INT(next_rate(6250),0);
    CHECK_EQ_INT(guarded[0],0xa5);CHECK_EQ_INT(guarded[NNGRAY_BYTES+1],0xa5);
    return check_summary("test_grayfreq");
}
