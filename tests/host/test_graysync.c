/* SPDX-License-Identifier: GPL-3.0-or-later */
/* graysync: the shades' dark share per phase and per cycle, the SAME and MIX
 * regions, the text pages, the raw command sequences on SPI3 (chip select,
 * 9-bit command frames, timeout), the sync schedule and argument checks. */
#define main graysync_main
#include "../../sdk/examples/graysync.c"
#undef main
#include "../../drivers/font3x5.h"
#include "check.h"
#include <stdlib.h>

static const struct nn_lib library = {.font3x5 = font3x5};
const struct nn_lib *__nn_lib = &library;

/* SPI3 and PORTD as the program sees them. A write to SPI_CNTRL with GO set
 * "sends" SPI_TX0; busy clears at once unless the test hangs it. */
static uint32_t spi_cntrl, spi_tx, gpiod = 0xffffffffu, other;
static uint32_t sent[8], sent_cs[8];
static unsigned nsent, hang;
static uint32_t spi_div = 7;

volatile uint32_t *host_reg(uint32_t addr)
{
    if (addr == SPI3_BASE + 0x20u) return &spi_tx;
    if (addr == SPI3_BASE + 0x04u) return &spi_div;
    if (addr == 0x50004008u + 0x40u * PORTD) return &gpiod;
    if (addr == SPI3_BASE) {
        /* Called for both reads and writes: a fresh GO bit is a transfer. */
        if ((spi_cntrl & 1u) && !hang) {
            if (nsent < 8) { sent[nsent] = (spi_cntrl >> 3 & 0x1fu) | spi_tx << 8; sent_cs[nsent] = gpiod & BIT(8); }
            ++nsent;
            spi_cntrl &= ~1u;
        }
        return &spi_cntrl;
    }
    return &other;
}

static uint8_t memory[1024];
static unsigned pos, writes;
intptr_t host_syscall(int n, intptr_t a, intptr_t b, intptr_t c)
{
    CHECK_EQ_INT(a, 7);
    if (n == SYS_LSEEK) { CHECK_EQ_INT(c, SEEK_SET); pos = (unsigned)b; return b; }
    CHECK_EQ_INT(n, SYS_WRITE);
    ++writes;
    CHECK(pos + (unsigned)c <= 1024);
    memcpy(memory + pos, (const void *)b, (size_t)c);
    pos += (unsigned)c;
    return c;
}

static int pixel(const uint8_t *f, unsigned x, unsigned y) { return f[x + (y / 8) * 128] >> (y % 8) & 1; }

static void shades(unsigned cycle, int boost)
{
    uint8_t ink[256], frames[5][1024];
    memset(ink, 0, sizeof ink);
    ink[3] = 0x81; ink[200] = 0x10;
    for (unsigned p = 0; p < cycle; ++p) {
        uint8_t guard[1026];
        guard[0] = guard[1025] = 0x5a;
        build(guard + 1, ink, cycle, p, boost);
        CHECK_EQ_INT(guard[0], 0x5a); CHECK_EQ_INT(guard[1025], 0x5a);
        memcpy(frames[p], guard + 1, 1024);
        CHECK_EQ_INT(memcmp(frames[p], ink, 256), 0);    /* text pages: ink, every phase */
    }
    for (unsigned level = 0; level < 4; ++level) {
        unsigned mix_per_phase[5] = {0}, mix_total = 0;
        for (unsigned y = 16; y < 64; ++y)
            for (unsigned x = level * 32; x < level * 32 + 32; ++x) {
                unsigned total = 0, want = pixel_phases(cycle, level, boost, x, y);
                CHECK_EQ_INT(want, dark_phases(cycle, level) + (boost && level == 1 && ((x ^ y) & 1u)));
                if (y >= 40) mix_total += want;
                for (unsigned p = 0; p < cycle; ++p) {
                    int d = pixel(frames[p], x, y);
                    total += (unsigned)d;
                    if (y < 40) CHECK_EQ_INT(d, p < want);     /* SAME: all together */
                    else mix_per_phase[p] += (unsigned)d;
                }
                CHECK_EQ_INT(total, want);                     /* the shade over a cycle */
            }
        /* MIX: each phase carries close to want/cycle of the area dark. */
        for (unsigned p = 0; p < cycle; ++p) {
            unsigned area = 32 * 24, ideal = mix_total / cycle;
            CHECK(abs((int)mix_per_phase[p] - (int)ideal) <= (int)area / 16);
        }
        /* No two horizontal neighbours in MIX share a phase at level 1/3. */
        if (cycle == 3 && level == 1 && !boost) {
            unsigned same = 0;
            for (unsigned y = 40; y < 64; ++y)
                for (unsigned x = 32; x < 63; ++x)
                    for (unsigned p = 0; p < cycle; ++p)
                        same += (unsigned)(pixel(frames[p], x, y) && pixel(frames[p], x + 1, y));
            CHECK(same < 24 * 31 / 8);
        }
    }
}

static void commands(void)
{
    for (unsigned m = 0; m < METHODS; ++m) {
        nsent = 0; gpiod = 0xffffffffu;
        CHECK_EQ_INT(send_commands(&methods[m]), 0);
        CHECK_EQ_INT(nsent, methods[m].count);
        for (unsigned i = 0; i < nsent; ++i) {
            CHECK_EQ_INT(sent[i] & 0x1fu, 9);                  /* 9-bit frames */
            CHECK_EQ_INT(sent[i] >> 8, methods[m].cmd[i]);     /* bit 8 clear: command */
            CHECK_EQ_INT(sent_cs[i], 0);                       /* chip select active (low) */
        }
        CHECK(gpiod & BIT(8));                                 /* released afterwards */
        CHECK_EQ_INT(gpiod, 0xffffffffu);                      /* other PORTD pins untouched */
    }
    /* The restore command always follows the change, and each ends where it began. */
    CHECK_EQ_INT(methods[1].cmd[1], 0xaf);
    CHECK_EQ_INT(methods[2].cmd[1], 0x23);
    CHECK_EQ_INT(methods[3].cmd[1], 0xa0);
    set_divider(3); CHECK_EQ_INT(spi_div, 3);
    spi_cntrl = 1u; hang = 1; set_divider(1); CHECK_EQ_INT(spi_div, 1);   /* busy forever: still bounded */
    hang = 0; spi_cntrl = 0; set_divider(KERNEL_DIV); CHECK_EQ_INT(spi_div, 7);
    {   /* FRM at 95 Hz goes to 76 Hz and back to 95. */
        struct config f = {10549, 3, 3, 0, 1, 0, 7};
        CHECK_EQ_INT(method_for(&f)->cmd[0], 0xa0); CHECK_EQ_INT(method_for(&f)->cmd[1], 0xa1);
        f.fast = 0; CHECK(method_for(&f) == &methods[3]);
        f.method = 1; f.fast = 1; CHECK(method_for(&f) == &methods[1]);
    }
    hang = 1; nsent = 0; spi_cntrl = 0;
    CHECK_EQ_INT(send_commands(&methods[1]), SYS_EIO);
    CHECK(gpiod & BIT(8));
    hang = 0; spi_cntrl = 0;
}

int main(void)
{
    shades(3, 0);
    shades(5, 0);
    shades(3, 1);
    shades(5, 1);
    /* Boost: level 1 averages 1/2 with c=3 (1 and 2 of 3) and stays below level 2. */
    {
        unsigned sum = 0;
        for (unsigned y = 0; y < 8; ++y)
            for (unsigned x = 0; x < 8; ++x) sum += pixel_phases(3, 1, 1, x, y);
        CHECK_EQ_INT(sum, 96);                             /* 64 pixels * 1.5 */
        CHECK_EQ_INT(pixel_phases(3, 2, 1, 1, 0), dark_phases(3, 2));
        CHECK_EQ_INT(pixel_phases(3, 1, 0, 1, 0), 1);
    }
    commands();

    uint8_t ink[256];
    struct config c = {13158, 1, 3, 2, 1, 1, 3};
    caption(ink, &c);
    unsigned set = 0;
    for (unsigned i = 0; i < 256; ++i) set += ink[i] != 0;
    CHECK(set > 60);

    uint8_t frame[1024];
    for (unsigned i = 0; i < 1024; ++i) frame[i] = (uint8_t)(i * 7u + 3u);
    memset(memory, 0, sizeof memory);
    CHECK_EQ_INT(write_run(7, frame, 0, 128), 0);
    CHECK_EQ_INT(write_run(7, frame, 128, 896), 0);
    CHECK_EQ_INT(memcmp(memory, frame, 1024), 0);
    CHECK_EQ_INT(writes, 2);

    /* The command goes out on the first phase of every n-th cycle only. */
    unsigned due = 0;
    for (uint32_t p = 0; p < 60; ++p) {
        due += (unsigned)sync_due(&c, p, 0);
        if (sync_due(&c, p, 0)) CHECK_EQ_INT(p % 6, 0);
        CHECK(sync_due(&c, p, 1));                         /* S: the next phase, whatever it is */
    }
    CHECK_EQ_INT(due, 10);
    c.every = 0;                                           /* the default: only on S */
    for (uint32_t p = 0; p < 60; ++p) CHECK(!sync_due(&c, p, 0));
    CHECK(sync_due(&c, 7, 1));
    c.method = 0; CHECK(!sync_due(&c, 0, 0)); CHECK(!sync_due(&c, 0, 1));

    c = (struct config){13158, 3, 5, 2, 0, 0, 7}; CHECK(valid(&c));
    c.div = 3; CHECK(valid(&c)); c.div = 1; CHECK(valid(&c));
    c.div = 0; CHECK(!valid(&c)); c.div = 5; CHECK(!valid(&c)); c.div = 7;
    c.fast = 2; CHECK(!valid(&c)); c.fast = 1; CHECK(valid(&c));
    c.boost = 2; CHECK(!valid(&c)); c.boost = 1; CHECK(valid(&c));
    c.period = 7999; CHECK(!valid(&c)); c.period = 40001; CHECK(!valid(&c)); c.period = 13158;
    c.cycle = 4; CHECK(!valid(&c)); c.cycle = 3;
    c.every = 0; CHECK(valid(&c)); c.every = 9; CHECK(!valid(&c)); c.every = 8; CHECK(valid(&c));
    c.method = 4; CHECK(!valid(&c));
    CHECK_EQ_INT(method_index("den"), 1); CHECK_EQ_INT(method_index("frm"), 3); CHECK_EQ_INT(method_index("x"), -1);
    unsigned v = 0;
    CHECK(number("125", 125, &v)); CHECK_EQ_INT(v, 125); CHECK(!number("126", 125, &v)); CHECK(!number("", 9, &v));
    return check_summary("test_graysync");
}
