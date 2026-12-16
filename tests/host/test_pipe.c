/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "check.h"
#include "../../fs/pipe.c"

static struct task self;
struct task *task_self(void) { return &self; }
struct task *waitq_pop(struct waitq *q) { (void)q; return 0; }
void sched_wake(struct task *t, int result) { (void)t; (void)result; }

static struct pipe *current;
static struct file *rd;
static unsigned blocked, drained;
static uint8_t consumed[128];
int sched_block_interruptible(struct waitq *q, uint32_t ms, uint32_t s)
{
    (void)ms; (void)s;
    ++blocked;
    if (q == &current->writable && !drained) {
        drained = (unsigned)p_read(rd, consumed, sizeof consumed);
        return 0;
    }
    return SYS_EINTR;
}

int main(void)
{
    uint8_t data[256], out[128];
    for (unsigned i = 0; i < sizeof data; ++i) data[i] = (uint8_t)i;
    for (unsigned head = 0; head < PIPE_SIZE; ++head) {
        struct pipe p = { .head = (uint16_t)head, .readers = 1, .writers = 1 };
        struct file r = { .priv = &p, .flags = O_RDONLY };
        struct file w = { .priv = &p, .flags = O_WRONLY };
        current = &p; rd = &r;
        blocked = drained = 0;
        CHECK_EQ_INT(p_write(&w, data, 100), 100);
        CHECK_EQ_INT(p_read(&r, out, 77), 77);
        CHECK(!memcmp(out, data, 77));
        CHECK_EQ_INT(p_write(&w, data + 100, 105), 105);
        CHECK_EQ_INT(p_read(&r, out, sizeof out), 128);
        CHECK(!memcmp(out, data + 77, 128));
        CHECK_EQ_INT(p.len, 0);
        CHECK_EQ_INT(p_write(&w, data, sizeof data), 256);
        CHECK_EQ_INT(blocked, 1);
        CHECK_EQ_INT(drained, 128);
        CHECK(!memcmp(consumed, data, 128));
        CHECK_EQ_INT(p_read(&r, out, sizeof out), 128);
        CHECK(!memcmp(out, data + 128, 128));
        CHECK_EQ_INT(p_read(&r, out, sizeof out), SYS_EINTR);
        p.writers = 0;
        CHECK_EQ_INT(p_read(&r, out, sizeof out), 0);
        p.readers = 0;
        CHECK_EQ_INT(p_write(&w, data, 1), -EPIPE);
    }
    return check_summary("test_pipe");
}
