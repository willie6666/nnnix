/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The protocol 47 reader (vox_proto.h). A packet is read as a short program
 * of steps, each asking for a VarInt, a few bytes of fields, bytes to skip or
 * a section's blocks; whatever is left of a packet when its steps are done is
 * skipped by its length, so unknown packets and trailing fields cost nothing.
 * Numbers on the wire are big-endian; the doubles and floats are converted
 * with 32-bit integer arithmetic (the board has no floating point helpers). */
#include "vox_proto.h"

enum { RD_VARINT, RD_FIELD, RD_SKIP, RD_BLOCKS };
#define LOGIN 0x100                       /* added to the packet ids of the login state */
/* Protocol 47 uses a three-byte frame length, enough for ten full columns. */
#define PACKET_MAX 0x1fffffu
#define SECTION_BYTES 8192u               /* 16x16x16 block words */
_Static_assert(VP_BULK_MAX * (10u + 16u * (SECTION_BYTES + 4096u) + 256u) + 4u <= PACKET_MAX,
               "a maximum bulk packet with skylight must fit");

static uint32_t be32(const uint8_t *b)
{
    return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
}

int32_t vp_f64_fix8(const uint8_t be[8])
{
    uint32_t hi = be32(be), lo = be32(be + 4);
    uint32_t neg = hi >> 31, e = (hi >> 20) & 0x7ffu;
    uint32_t mh = (hi & 0xfffffu) | 0x100000u, mag, inexact;
    if (e == 0x7ffu) return 0;                                  /* infinity, NaN */
    if (!e) return neg && ((hi & 0xfffffu) | lo) ? -1 : 0;      /* zero, subnormal */
    /* value * 256 = M * 2^(e - 1067), M = mh:lo, 53 bits */
    if (e >= 1067u - 21u) return neg ? INT32_MIN : INT32_MAX;   /* 2^31 or more */
    uint32_t k = 1067u - e;                                     /* 22 or more */
    if (k >= 53u) { mag = 0; inexact = 1; }
    else if (k >= 32u) {
        k -= 32u;
        mag = mh >> k;
        inexact = (mh & ((1u << k) - 1u)) || lo;
    } else {
        mag = mh << (32u - k) | lo >> k;
        inexact = (lo & ((1u << k) - 1u)) != 0;
    }
    return neg ? (int32_t)(0u - mag - inexact) : (int32_t)mag;
}

uint16_t vp_f32_angle(const uint8_t be[4])
{
    uint32_t w = be32(be), neg = w >> 31, e = (w >> 23) & 0xffu;
    uint32_t m = (w & 0x7fffffu) | 0x800000u, q, inexact;
    if (e == 0xffu) return 0;
    if (!e) return neg && (w & 0x7fffffu) ? 0xffffu : 0;
    /* degrees * 65536 / 360 = M * 2^(e - 134) / 360 */
    if (e < 134u) {
        uint32_t k = 134u - e;
        if (k >= 16u) { q = 0; inexact = 1; }                  /* M < 2^24 <= 360 << k */
        else { uint32_t d = 360u << k; q = m / d; inexact = m % d != 0; }
    } else {
        /* Only the angle modulo a turn counts: M << n modulo 360 << 16. */
        const uint32_t turn = 360u << 16;
        uint32_t x = m;                                         /* m < turn */
        for (uint32_t n = e - 134u; n; --n) { x <<= 1; if (x >= turn) x -= turn; }
        q = x / 360u;
        inexact = x % 360u != 0;
    }
    return (uint16_t)(neg ? 0u - q - inexact : q);
}

static void event(struct vp *p, uint8_t type, int32_t a, int32_t b, int32_t c, int32_t d)
{
    struct vp_event e = { type, { a, b, c, d, 0, 0 }, 0 };
    p->sink->event(p->sink->ctx, &e);
}

__attribute__((noinline)) static void event2(struct vp *p, uint8_t type, int32_t a, int32_t b)
{ event(p, type, a, b, 0, 0); }

#ifdef VOX_MOB
static struct vp_mob *mob_find(struct vp *p, uint32_t key)
{
    for (unsigned i = 0; i < VP_MOB_MAX; ++i)
        if (p->mob[i].key == key) return &p->mob[i];
    return 0;
}

/* Maximum distance along an axis in wire units, without multiplication.
 * Both the player and entity coordinates are within the fixed-point limit. */
static uint32_t mob_distance(const int32_t pos[3], const int32_t view[3])
{
    uint32_t far = 0;
    for (unsigned a = 0; a < 3; ++a) {
        int32_t d = pos[a] - (view[a] >> 7);
        uint32_t n = (uint32_t)(d < 0 ? -d : d);
        if (n > far) far = n;
    }
    return far;
}

static struct vp_mob *mob_slot(struct vp *p, const int32_t pos[3])
{
    struct vp_mob *m = mob_find(p, 0);
    if (m || !p->mob_view) return m;
    uint32_t far = mob_distance(pos, p->mob_view);
    for (unsigned i = 0; i < VP_MOB_MAX; ++i) {
        uint32_t n = mob_distance(p->mob[i].pos, p->mob_view);
        if (n > far) { far = n; m = &p->mob[i]; }
    }
    return m;
}
#endif

/* want() and step() out of line: inlined into vp_feed they cost about 360
 * bytes more (spills of its big frame); the stack stays the same. */
__attribute__((noinline)) static void want(struct vp *p, uint8_t read, uint32_t n)
{
    p->read = read;
    p->need = n;
    p->got = 0;
    p->v = 0;
    p->shift = 0;
}

static void fatal(struct vp *p, int why)
{
    p->fatal = 1;
    event2(p, VP_FATAL, why, 0);
}

/* Include all walkable Q12 coordinates plus the window's fringe. */
static int chunk_coord_ok(int32_t c) { return c == (int16_t)c; }

static int varint_byte_ok(unsigned shift, uint8_t c) { return shift != 28 || c <= 0x0fu; }

/* 1 when the VarInt is complete. */
static int varint(struct vp *p, uint8_t c)
{
    if (!varint_byte_ok(p->shift, c)) { fatal(p, 3); return 0; }
    p->v |= (uint32_t)(c & 0x7fu) << p->shift;
    if (!(c & 0x80u)) return 1;
    p->shift += 7;
    return 0;
}

static unsigned sections(uint16_t mask)
{
    unsigned n = 0;
    for (; mask; mask &= (uint16_t)(mask - 1u)) ++n;
    return n;
}

/* Light arrays (block light, and sky light when sent) and the biomes. */
static uint32_t tail_bytes(const struct vp *p)
{
    return (sections(p->mask) << (p->colsky ? 12 : 11)) + (p->ground ? 256u : 0u);
}

static void column(struct vp *p)
{
    event(p, VP_COLUMN, p->cx, p->cz, p->mask, p->ground);
    p->sy = 0xff;
}

/* Window 0 has 45 slots, a big chest's 90. Stream one item at a time, skipping its uncompressed
 * NBT before starting the next one. field[0..7] is scratch, the rest holds a
 * bounded nesting stack of (tag type, list count) pairs. No recursion. */
__attribute__((noinline)) static void inventory(struct vp *p)
{
    const uint8_t *f = p->field;
    unsigned tag, size;
    switch (p->step) {
    case 0: p->step = 1; want(p, RD_FIELD, 3); return;
    case 1:
        p->cx = 0;  /* high byte of the event slot identifies its window */
        if (p->pid == 0x2f && f[0] == 255 && f[1] == 255 && f[2] == 255) {
            p->bulk_i = 45; p->bulk_n = 46;   /* carried stack */
            goto next;
        }
        if (f[1] || f[2] > 90) return;            /* a big chest's window: 54 + 36 */
        p->cx = f[0] << 8;
        p->bulk_i = p->pid == 0x30 ? 0 : f[2];
        p->bulk_n = p->pid == 0x30 ? f[2] : f[2] + 1;
        goto next;
    case 2:
        p->mask = f[0] * 256u + f[1];
        if (p->mask == 65535) {
            event2(p, VP_ITEM, p->cx + p->bulk_i++, 0);
            goto next;
        }
        p->step = 3; want(p, RD_FIELD, 4); return;
    case 3:
        event(p, VP_ITEM, p->cx + p->bulk_i++, p->mask, f[0], f[1] * 256 + f[2]);
        if (!f[3]) goto next;
        p->sy = 0;
        p->ground = f[3];
        goto name;
    case 4: p->step = 5; want(p, RD_SKIP, f[0]*256u + f[1]); return;
    case 5: tag = p->ground; goto value;
    case 6: /* Next tag in a compound */
        if (!f[0]) { --p->sy; goto pop; }
        p->ground = f[0];
        goto name;
    case 7: /* List */
        if (be32(f+1) > 65535 || (!f[0] && be32(f+1))) return;
        if (!be32(f+1)) goto pop;
        p->field[8 + p->sy*3] = f[0];
        p->field[9 + p->sy*3] = f[3];
        p->field[10 + p->sy*3] = f[4];
        ++p->sy;
        goto pop;
    case 8: size = f[0] * 256u + f[1]; goto skip;
    case 9:
        size = be32(f);
        if (size > p->left / (p->ground == 11 ? 4u : 1u)) return;
        if (p->ground == 11) size *= 4;
        goto skip;
    case 10: goto pop;
    }
next:
    if (p->bulk_i >= p->bulk_n) return;
    p->step = 2; want(p, RD_FIELD, 2); return;
name:
    p->step = 4; want(p, RD_FIELD, 2); return;
pop:
    while (p->sy) {
        uint8_t *top = p->field + 8 + (p->sy-1)*3;
        tag = top[0];
        if (!tag) { p->step = 6; want(p, RD_FIELD, 1); return; }
        if (top[1] || top[2]) {
            if (!top[2]--) --top[1];
            goto value;
        }
        --p->sy;
    }
    goto next;
value:
    if (p->sy >= 16) return;
    if (tag == 10) { p->field[8 + p->sy++*3] = 0; goto pop; }
    if (tag == 9) { p->step = 7; want(p, RD_FIELD, 5); return; }
    if (tag == 8) { p->step = 8; want(p, RD_FIELD, 2); return; }
    if (tag == 7 || tag == 11) { p->ground = tag; p->step = 9; want(p, RD_FIELD, 4); return; }
    if (tag < 1 || tag > 6) return;
    size = 1u << (tag < 5 ? tag - 1 : tag - 3);
skip:
    p->step = 10; want(p, RD_SKIP, size);
}

/* Validate coordinates before any sink can multiply them by 16. */
__attribute__((noinline)) static int chunk_pos(struct vp *p, const uint8_t *f)
{
    p->cx = (int32_t)be32(f);
    p->cz = (int32_t)be32(f + 4);
    return chunk_coord_ok(p->cx) && chunk_coord_ok(p->cz);
}

/* The packet's next step, after its last read completed. */
_Static_assert(sizeof(((struct vp *)0)->field) >= 33 && VP_NAME_MAX < 33 &&
               VP_BULK_MAX * 10 <= sizeof(((struct vp *)0)->field), "field must fit position, name and byte counter");
__attribute__((noinline)) static void step(struct vp *p)
{
    const uint8_t *f = p->field;
    int32_t v = (int32_t)p->v;
    switch (p->pid) {
    case LOGIN + 0x02:                                  /* Login Success: UUID, name */
        switch (p->step++) {
        case 0: want(p, RD_VARINT, 0); return;
        case 1: want(p, RD_SKIP, p->v); return;
        case 2: want(p, RD_VARINT, 0); return;
        case 3: want(p, RD_FIELD, p->v > VP_NAME_MAX ? VP_NAME_MAX : p->v); return;
        }
        p->field[p->got] = 0;
        p->play = 1;
        {
            struct vp_event e = { VP_LOGIN, { 0 }, (const char *)f };
            p->sink->event(p->sink->ctx, &e);
        }
        break;
    case LOGIN + 0x01: fatal(p, 1); return;             /* Encryption Request */
    case LOGIN + 0x03: fatal(p, 2); return;             /* Set Compression */
    case LOGIN + 0x00:                                  /* Disconnect */
    case 0x40:
        if (!p->step++) { want(p, RD_VARINT, 0); return; }
        event2(p, VP_KICK, v, 0);
        break;
    case 0x02:                                          /* Chat */
        if (!p->step++) { want(p, RD_VARINT, 0); return; }
        if (p->step == 2) {
            if (p->v > p->left) { event2(p, VP_BAD, 2, 0); break; }
            p->count = p->v;
            want(p, RD_FIELD, p->v < sizeof p->field ? p->v : sizeof p->field);
            return;
        }
        goto ui;
    case 0x06: case 0x09: case 0x2b:                    /* Health, held item, game state */
    case 0x2d: case 0x2e: case 0x31: case 0x32:         /* Open/close window, its property, transaction */
        if (!p->step++) {
            want(p, RD_FIELD, p->left < sizeof p->field ? p->left : sizeof p->field);
            return;
        }
    ui: {
        int chat = p->pid == 2;
        struct vp_event e = { chat ? VP_CHAT : VP_UI, { chat ? (int32_t)p->count : p->pid, p->got }, (const char *)f };
        p->sink->event(p->sink->ctx, &e);
        break;
    }
#ifdef VOX_MOB
    case 0x13:                                          /* Destroy Entities: count, ids (all VarInts) */
        if (!p->step) { p->step = 1; want(p, RD_VARINT, 0); return; }
        if (p->step == 1) {
            if (p->v > p->left) goto bad;                /* each id needs at least one byte */
            p->count = p->v;
            p->step = 2;
        } else {
            struct vp_mob *m = mob_find(p, p->v + 1u);
            if (m) m->key = 0;
            --p->count;
        }
        if (p->count) { want(p, RD_VARINT, 0); return; }
        break;
    case 0x0f: case 0x15: case 0x17: case 0x18: {        /* Spawn Mob / Relative Move [+ Look] / Teleport */
        unsigned spawn = p->pid == 0x0f;
        if (!p->step++) { want(p, RD_VARINT, 0); return; }
        if (p->step == 2) {
            if (v < 0) break;
            p->count = p->v + 1u;
            static const uint8_t widths[] = {
                [0x0f - 0x0f] = 23, [0x15 - 0x0f] = 4, [0x17 - 0x0f] = 6, [0x18 - 0x0f] = 15
            };
            unsigned len = widths[p->pid - 0x0f];
            want(p, RD_FIELD, len); return;
        }
        struct vp_mob *m = mob_find(p, p->count);
        unsigned type = spawn ? *f++ : 0;
        if (spawn && type - 50u > 18u && type - 90u > 11u && type != 120u) {
            if (m) m->key = 0;                           /* an ID reused by an unsupported type */
            break;
        }
        if (!m && !spawn) break;
        /* The two relative packets have the short fields. */
        unsigned relative = p->got <= 6u;
        int32_t pos[3];
        for (unsigned a = 0; a < 3; ++a) {
            if (relative) pos[a] = m->pos[a] + (int8_t)*f++;
            else { pos[a] = (int32_t)be32(f); f += 4; }
            if ((uint32_t)pos[a] + 16777216u > 33554432u) {
                if (m) m->key = 0;
                goto done_mob;
            }
        }
        if (!m) m = mob_slot(p, pos);
        if (m) {
            m->key = p->count;
            if (spawn) m->type = (uint8_t)type;          /* no metadata-dependent dimensions yet */
            for (unsigned a = 0; a < 3; ++a) m->pos[a] = pos[a];
        }
    done_mob:
        break;
    }
#endif
    case 0x2f: case 0x30: inventory(p); return;
    case 0x00:                                          /* Keep Alive */
        if (!p->step++) { want(p, RD_VARINT, 0); return; }
        event2(p, VP_KEEPALIVE, v, 0);
        break;
    case 0x01:                                          /* Join Game: int eid, u8 mode, i8 dim */
    case 0x07:                                          /* Respawn: int dim, u8 difficulty, u8 mode */
        if (!p->step++) { want(p, RD_FIELD, 6); return; }
#ifdef VOX_MOB
        for (unsigned i = 0; i < VP_MOB_MAX; ++i) p->mob[i].key = 0;
#endif
        if (p->pid == 0x01) {
            p->sky = (int8_t)f[5] == 0;
            event(p, VP_JOIN, (int32_t)be32(f), f[4], (int8_t)f[5], 0);
        } else {
            p->sky = be32(f) == 0;
            event2(p, VP_RESPAWN, (int32_t)be32(f), f[5]);
        }
        break;
    case 0x08:                                          /* Player Position And Look */
        if (!p->step++) { want(p, RD_FIELD, 33); return; }
        {
            struct vp_event e = { VP_POSITION, { vp_f64_fix8(f), vp_f64_fix8(f + 8), vp_f64_fix8(f + 16),
                                  vp_f32_angle(f + 24), (int16_t)vp_f32_angle(f + 28), (int8_t)f[32] }, 0 };
            p->sink->event(p->sink->ctx, &e);
        }
        break;
    case 0x23:                                          /* Block Change: position, VarInt */
        if (!p->step++) { want(p, RD_FIELD, 8); return; }
        if (p->step == 2) { want(p, RD_VARINT, 0); return; }
        {
            uint32_t hi = be32(f), lo = be32(f + 4);
            event(p, VP_BLOCK, (int32_t)hi >> 6, (int32_t)((hi << 26 | lo >> 6) & 0xfff00000u) >> 20,
                  (int32_t)(lo << 6) >> 6, v);
        }
        break;
    case 0x22:                                          /* Multi Block Change */
        switch (p->step) {
        case 0: p->step = 1; want(p, RD_FIELD, 8); return;
        case 1:
            if (!chunk_pos(p, f)) goto bad;
            p->step = 2; want(p, RD_VARINT, 0); return;
        case 2: if (p->v > p->left / 3u) goto bad; p->count = p->v; p->step = 3; break;
        case 4: p->step = 5; want(p, RD_VARINT, 0); return;     /* the record's xz, y are in field */
        case 5:
            event(p, VP_BLOCK, p->cx * 16 + (f[0] >> 4), f[1], p->cz * 16 + (f[0] & 15), v);
            --p->count;
            p->step = 3;
            break;
        }
        if (p->count) { p->step = 4; want(p, RD_FIELD, 2); return; }
        break;
    case 0x21:                                          /* Chunk Data */
    case 0x26:                                          /* Map Chunk Bulk */
        switch (p->step) {
        case 0: p->step = 1; want(p, RD_FIELD, p->pid == 0x21 ? 11 : 1); return;
        case 1:
            if (p->pid == 0x21) {
                if (!chunk_pos(p, f)) goto bad;
                p->ground = f[8];
                p->mask = (uint16_t)(f[9] << 8 | f[10]);
                p->colsky = p->sky;
            } else p->colsky = f[0];
            p->step = 2;
            want(p, RD_VARINT, 0);                      /* 0x21: data size; 0x26: columns */
            return;
        case 2:
            if (p->pid == 0x21) {
                if (p->v != p->left) goto bad;
                if (p->ground && !p->mask) {
                    if (p->v != 0 && p->v != 256) goto bad;
                    event2(p, VP_UNLOAD, p->cx, p->cz);
                    goto done;
                }
                if (p->v != sections(p->mask) * SECTION_BYTES + tail_bytes(p)) goto bad;
                column(p);
                goto next_section;
            }
            if (p->v > VP_BULK_MAX) { event2(p, VP_BULK_SKIPPED, v, 0); goto done; }
            p->bulk_n = (uint8_t)p->v;
            p->bulk_i = 0;
            p->step = 4;
            want(p, RD_FIELD, 10u * p->bulk_n);
            return;
        case 4: {
            uint32_t bytes = 0;
            for (unsigned i = 0; i < p->bulk_n; ++i) {
                const uint8_t *b = f + 10u * i;
                if (!chunk_pos(p, b)) goto bad;
                p->mask = (uint16_t)(b[8] << 8 | b[9]);
                p->ground = 1;
                bytes += sections(p->mask) * SECTION_BYTES + tail_bytes(p);
            }
            if (bytes != p->left) goto bad;
            goto next_column;
        }
        case 10: goto next_section;                     /* a section's blocks went by */
        case 11:                                      /* the whole column is now received */
            if (p->ground) event(p, VP_READY, p->cx, p->cz, p->mask, 0);
            if (p->pid == 0x21) goto done;
            goto next_column;
        }
        goto done;
    next_column:
        if (p->bulk_i == p->bulk_n) goto done;
        f += 10u * p->bulk_i;
        p->cx = (int32_t)be32(f);
        p->cz = (int32_t)be32(f + 4);
        p->mask = (uint16_t)(f[8] << 8 | f[9]);
        p->ground = 1;
        ++p->bulk_i;
        column(p);
    next_section: {
            unsigned sy = p->sy == 0xff ? 0 : p->sy + 1u;
            while (sy < 16 && !(p->mask >> sy & 1u)) ++sy;
            if (sy < 16) { p->sy = (uint8_t)sy; p->step = 10; want(p, RD_BLOCKS, SECTION_BYTES); return; }
            p->step = 11;
            want(p, RD_SKIP, tail_bytes(p));
            return;
        }
    default:
        break;                                          /* not needed: skipped */
    }
done:
    p->done = 1;
    return;
bad:
    event2(p, VP_BAD, p->pid, 0);
    p->done = 1;
}

static void end_packet(struct vp *p)
{
    p->in_packet = 0;
    want(p, RD_VARINT, 0);                              /* the next length */
}

/* After a read completed: run the packet's steps until one needs bytes. */
static void advance(struct vp *p)
{
    if (p->done) { end_packet(p); return; }             /* its skipped tail is over */
    if (p->pid < 0) {
        if (p->v >= LOGIN) { fatal(p, 3); return; }
        p->pid = (int32_t)p->v + (p->play ? 0 : LOGIN);
        p->step = 0;
    }
    for (;;) {
        p->read = 0xff;
        step(p);
        if (p->fatal) return;
        if (p->done || p->read == 0xff) {               /* the rest is skipped */
            p->done = 1;
            if (p->left) want(p, RD_SKIP, p->left);
            else end_packet(p);
            return;
        }
        if (p->read == RD_VARINT || p->need) {
            if (!p->left) { event2(p, VP_BAD, p->pid & 0xff, 0); end_packet(p); }
            return;
        }
        /* a read of nothing completes at once */
    }
}

void vp_init(struct vp *p, const struct vp_sink *sink)
{
    uint8_t *b = (uint8_t *)p;
    for (unsigned i = 0; i < sizeof *p; ++i) b[i] = 0;
    p->sink = sink;
    p->sky = 1;
    want(p, RD_VARINT, 0);
}

void vp_feed(struct vp *p, const uint8_t *b, uint32_t n)
{
    while (n && !p->fatal) {
        if (!p->in_packet) {                            /* the next packet's length */
            uint8_t c = *b++;
            --n;
            if (!varint(p, c)) continue;
            if (!p->v || p->v > PACKET_MAX) { fatal(p, 3); return; }
            p->left = p->v;
            p->in_packet = 1;
            p->done = 0;
            p->pid = -1;
            p->odd = 0;
            want(p, RD_VARINT, 0);
            continue;
        }
        uint32_t avail = n < p->left ? n : p->left, take = 1;
        int complete = 0;
        switch (p->read) {
        case RD_VARINT:
            complete = varint(p, *b);
            break;
        case RD_FIELD:
            take = p->need - p->got < avail ? p->need - p->got : avail;
            for (uint32_t i = 0; i < take; ++i) p->field[p->got + i] = b[i];
            p->got = (uint16_t)(p->got + take);
            complete = p->got == p->need;
            break;
        case RD_SKIP:
            take = p->need < avail ? p->need : avail;
            p->need -= take;
            complete = !p->need;
            break;
        case RD_BLOCKS: {
            take = p->need < avail ? p->need : avail;
            unsigned index = (SECTION_BYTES - p->need) / 2u;
            uint32_t used = 0, words;
            if (p->odd) {                               /* a word split between two pieces */
                uint8_t w[2] = { p->odd_byte, b[0] };
                if (p->sink->blocks) p->sink->blocks(p->sink->ctx, p->cx, p->cz, p->sy, index++, w, 1);
                p->odd = 0;
                used = 1;
            }
            words = (take - used) / 2u;
            if (words && p->sink->blocks) p->sink->blocks(p->sink->ctx, p->cx, p->cz, p->sy, index, b + used, words);
            used += words * 2u;
            if (used < take) { p->odd = 1; p->odd_byte = b[used]; }
            p->need -= take;
            complete = !p->need;
            break;
        }
        }
        b += take;
        n -= take;
        p->left -= take;
        if (p->fatal) return;
        if (complete) advance(p);
        else if (!p->left) {                            /* the packet ended inside a read */
            if (!p->done) event2(p, VP_BAD, p->pid & 0xff, 0);
            end_packet(p);
        }
    }
}
