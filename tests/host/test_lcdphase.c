/* SPDX-License-Identifier: GPL-3.0-or-later */
/* All write orders must leave identical RAM, cover every byte exactly once,
 * reset the previous file position and stop on failed/short transfers. */
#define main lcdphase_main
#include "../../sdk/examples/lcdphase.c"
#undef main
#include "check.h"

static uint8_t memory[1024], coverage[1024];
static unsigned position, writes, first_offset, fail_at;
static int seek_fail, short_write;

intptr_t host_syscall(int n,intptr_t a,intptr_t b,intptr_t c)
{
    CHECK_EQ_INT(a,7);
    if (n==SYS_LSEEK) {
        if (seek_fail) return SYS_EINVAL;
        CHECK_EQ_INT(c,SEEK_SET);CHECK(b>=0 && b<1024);
        position=(unsigned)b;return b;
    }
    CHECK_EQ_INT(n,SYS_WRITE);
    if (++writes==fail_at) return short_write ? c-1 : SYS_EIO;
    if (writes==1) first_offset=position;
    CHECK(position+(unsigned)c<=1024);
    for (unsigned i=0;i<(unsigned)c;++i) {
        memory[position]=((const uint8_t *)b)[i];++coverage[position++];
    }
    return c;
}

int main(void)
{
    uint8_t frame[1024];
    for (unsigned i=0;i<1024;++i) frame[i]=(uint8_t)(i*37u+i/128);
    for (unsigned order=0;order<4;++order) {
        memset(memory,0,sizeof memory);memset(coverage,0,sizeof coverage);
        position=913;writes=0;
        CHECK_EQ_INT(write_frame(7,frame,order),0);
        CHECK_EQ_INT(memcmp(memory,frame,1024),0);
        for (unsigned i=0;i<1024;++i) CHECK_EQ_INT(coverage[i],1);
        CHECK_EQ_INT(writes,order==0 ? 1 : order==1 ? 8 : 64);
        CHECK_EQ_INT(first_offset,order==1 ? 896 : order==3 ? 112 : 0);
        struct config c={25000,44,2,1,order};
        CHECK(valid(&c));c.duty=56;CHECK(valid(&c));
        c.period=10000;CHECK(!valid(&c));c.duty=0;CHECK(valid(&c));
        c.duty=100;CHECK(valid(&c));c.order=4;CHECK(!valid(&c));
    }
    writes=0;fail_at=3;
    CHECK_EQ_INT(write_frame(7,frame,1),SYS_EIO);CHECK_EQ_INT(writes,3);
    writes=0;short_write=1;
    CHECK_EQ_INT(write_frame(7,frame,2),SYS_EIO);CHECK_EQ_INT(writes,3);
    writes=0;seek_fail=1;
    CHECK_EQ_INT(write_frame(7,frame,0),SYS_EINVAL);CHECK_EQ_INT(writes,0);
    return check_summary("test_lcdphase");
}
