/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Protocol-47 bounded living-entity lifecycle, including one-byte fragmented packets and a
 * destroy list longer than the client's complete field buffer. */
#include "../../bin/vox_proto.h"
#include "check.h"
#include <string.h>

static unsigned bad;
static void event(void *c, const struct vp_event *e) { (void)c; bad += e->type == VP_BAD; }
static const struct vp_sink sink = { event, 0, 0 };
static unsigned var(uint8_t *b, uint32_t v)
{
    unsigned n = 0;
    do { b[n++] = (v & 127) | (v > 127 ? 128 : 0); v >>= 7; } while (v);
    return n;
}
static void stream(struct vp *p, unsigned id, const uint8_t *b, unsigned n)
{
    uint8_t head[8];
    unsigned l = var(head, n + 1);
    head[l++] = (uint8_t)id;
    for (unsigned i=0; i<l; ++i) vp_feed(p, head+i, 1);
    for (unsigned i=0; i<n; ++i) vp_feed(p, b+i, 1);
    CHECK(!p->in_packet && !p->fatal);
}
static void be(uint8_t *b, int32_t x)
{
    for (unsigned i=0; i<4; ++i) b[i] = (uint8_t)((uint32_t)x >> (24 - i*8));
}
static void spawn(struct vp *p, uint32_t id, unsigned type, int32_t x)
{
    uint8_t b[32];
    unsigned n = var(b, id);
    memset(b+n, 0, 23);
    b[n] = (uint8_t)type; be(b+n+1, x); be(b+n+5, 144); be(b+n+9, -97); b[n+22] = 127;
    stream(p, 0x0f, b, n+23);
}
static const struct vp_mob *mob(const struct vp *p, uint32_t key)
{
    for (unsigned i=0; i<VP_MOB_MAX; ++i) if (p->mob[i].key == key) return &p->mob[i];
    return 0;
}
static unsigned active(const struct vp *p)
{
    unsigned n=0;
    for (unsigned i=0; i<VP_MOB_MAX; ++i) n += p->mob[i].key != 0;
    return n;
}
int main(void)
{
    struct vp p;
    uint8_t b[768];
    vp_init(&p, &sink); p.play = 1;
    for (unsigned type=0; type<256; ++type) {
        const int supported = (type >= 50 && type <= 68) || (type >= 90 && type <= 101) || type == 120;
        spawn(&p, 17, type, 33);
        const struct vp_mob *m = mob(&p, 18);
        CHECK_EQ_INT(!!m, supported);
        if (m) { CHECK_EQ_INT(m->type, type); CHECK_EQ_INT(m->pos[0], 33); }
    }
    CHECK_EQ_INT(active(&p), 0); /* Last type unsupported, same ID, clears old mob. */
    spawn(&p, 0, 92, 33);
    spawn(&p, 5000, 90, 222);
    const struct vp_mob *cow = mob(&p, 1), *pig = mob(&p, 5001);
    CHECK(cow && pig);
    if (!cow || !pig) return check_summary("test_vox_mob_proto");
    CHECK_EQ_INT(cow->pos[2], -97);
    CHECK_EQ_INT(pig->pos[0], 222);
    stream(&p, 0x15, (const uint8_t[]){1, 0xff, 2, 3, 1}, 5); CHECK_EQ_INT(cow->pos[0], 33);
    stream(&p, 0x15, (const uint8_t[]){0, 0xff, 2, 3, 1}, 5); CHECK_EQ_INT(cow->pos[0], 32);
    stream(&p, 0x17, (const uint8_t[]){0, 128, 0, 127, 250, 3, 0}, 7);
    CHECK_EQ_INT(cow->pos[0], -96); CHECK_EQ_INT(cow->pos[2], 33);
    stream(&p, 0x15, (const uint8_t[]){0, 1, 2, 3}, 4); CHECK_EQ_INT(bad, 1); CHECK_EQ_INT(cow->pos[0], -96);
    spawn(&p, 0, 51, 9); CHECK_EQ_INT(cow->type, 51); CHECK_EQ_INT(cow->pos[0], 9);
    unsigned n = var(b, 5000);
    memset(b+n, 0, 15); be(b+n, -1000); be(b+n+4, 20); be(b+n+8, 800);
    stream(&p, 0x18, b, n+15); CHECK_EQ_INT(pig->pos[0], -1000); CHECK_EQ_INT(pig->pos[2], 800);
    n = var(b, 341); memset(b+n, 1, 339); n += 339; n += var(b+n, 5000); b[n++] = 0;
    stream(&p, 0x13, b, n); CHECK_EQ_INT(active(&p), 0);
    spawn(&p, 4, 92, INT32_MIN); CHECK_EQ_INT(active(&p), 0);
    spawn(&p, 4, 92, 16777216); CHECK(mob(&p, 5));
    stream(&p, 0x15, (const uint8_t[]){4, 127, 0, 0, 1}, 5); CHECK_EQ_INT(active(&p), 0);
    spawn(&p, 4, 92, -16777216); CHECK(mob(&p, 5));
    stream(&p, 0x15, (const uint8_t[]){4, 128, 0, 0, 1}, 5); CHECK_EQ_INT(active(&p), 0);
    for (unsigned op=1; op<=7; op+=6) {
        spawn(&p, 127, 92, 2); spawn(&p, 128, 120, -86);
        stream(&p, op, (const uint8_t[6]){0}, 6);
        CHECK_EQ_INT(active(&p), 0);
    }

    for (unsigned i=0; i<VP_MOB_MAX; ++i) spawn(&p, i, 90, (int32_t)(400 + i*100));
    CHECK_EQ_INT(active(&p), VP_MOB_MAX);
    spawn(&p, 99, 92, 8); CHECK(!mob(&p, 100));   /* No camera: preserve the first slots. */
    const int32_t camera[3] = {0};
    p.mob_view = camera;
    spawn(&p, 99, 92, 800); CHECK(!mob(&p, 100)); /* Further than the farthest. */
    int32_t farthest = (int32_t)(400 + (VP_MOB_MAX-1)*100);
    spawn(&p, 99, 92, -farthest); CHECK(!mob(&p, 100)); /* Preserve ties. */
    spawn(&p, 99, 92, 8); CHECK(mob(&p, 100)); CHECK(!mob(&p, VP_MOB_MAX));
    CHECK_EQ_INT(active(&p), VP_MOB_MAX);
    stream(&p, 0x13, (const uint8_t[]){2, 1, 99}, 3); CHECK_EQ_INT(active(&p), VP_MOB_MAX-2);
    spawn(&p, 99, 50, 800); CHECK(mob(&p, 100)); /* Free slots take any in-bounds entity. */
    vp_init(&p, &sink); CHECK_EQ_INT(active(&p), 0); CHECK(!p.mob_view);
    return check_summary("test_vox_mob_proto");
}
