/* SPDX-License-Identifier: GPL-3.0-or-later */
/* bin/vox_proto.c against tools/mcprobe.py: each STREAM EVENTS pair given
 * (a capture of what a server sent, and the reference decoder's event lines)
 * is fed in pieces of 1, 2, 3, 7 and random sizes, and must give exactly the
 * same lines each time. Then the number conversions on their own.
 *
 *   test_vox_proto STREAM EVENTS [STREAM EVENTS ...]
 */
#include "../../bin/vox_proto.c"
#include "check.h"
#include <stdlib.h>
#include <string.h>

struct out {
    char *text;
    size_t len, cap;
    uint8_t section[8192];
    unsigned filled;
};

static void put(struct out *o, const char *line)
{
    size_t n = strlen(line);
    if (o->len + n + 1 > o->cap) {
        o->cap = (o->cap + n + 1) * 2;
        o->text = realloc(o->text, o->cap);
    }
    memcpy(o->text + o->len, line, n);
    o->len += n;
    o->text[o->len++] = '\n';
}

static uint32_t crc32(const uint8_t *b, size_t n)
{
    uint32_t c = 0xffffffffu;
    while (n--) {
        c ^= *b++;
        for (int k = 0; k < 8; ++k) c = c >> 1 ^ (0xedb88320u & (0u - (c & 1u)));
    }
    return ~c;
}

static void on_event(void *ctx, const struct vp_event *e)
{
    struct out *o = ctx;
    char line[160];
    const int32_t *v = e->v;
    switch (e->type) {
    case VP_READY: case VP_ITEM: case VP_UI: return;   /* exercised by the client simulator */
    case VP_LOGIN: snprintf(line, sizeof line, "login %s", e->text); break;
    case VP_JOIN: snprintf(line, sizeof line, "join %d %d %d", v[0], v[1], v[2]); break;
    case VP_RESPAWN: snprintf(line, sizeof line, "respawn %d %d", v[0], v[1]); break;
    case VP_KEEPALIVE: snprintf(line, sizeof line, "keepalive %d", v[0]); break;
    case VP_POSITION:
        snprintf(line, sizeof line, "position %d %d %d %d %d %d", v[0], v[1], v[2], v[3], v[4], v[5]);
        break;
    case VP_COLUMN: snprintf(line, sizeof line, "column %d %d %d %d", v[0], v[1], v[2], v[3]); break;
    case VP_UNLOAD: snprintf(line, sizeof line, "unload %d %d", v[0], v[1]); break;
    case VP_BULK_SKIPPED: snprintf(line, sizeof line, "bulk_skipped %d", v[0]); break;
    case VP_BLOCK: snprintf(line, sizeof line, "block %d %d %d %d", v[0], v[1], v[2], v[3]); break;
    case VP_CHAT: snprintf(line, sizeof line, "chat %d", v[0]); break;
    case VP_KICK: snprintf(line, sizeof line, "kick %d", v[0]); break;
    default: snprintf(line, sizeof line, "event %d %d", e->type, v[0]); break;
    }
    put(o, line);
}

/* A section's line once its 4096 words have come, in order. */
static void on_blocks(void *ctx, int32_t cx, int32_t cz, unsigned sy, unsigned index, const uint8_t *le, unsigned count)
{
    struct out *o = ctx;
    if (index != o->filled / 2) { put(o, "blocks out of order"); return; }
    memcpy(o->section + o->filled, le, count * 2u);
    o->filled += count * 2u;
    if (o->filled < sizeof o->section) return;
    unsigned solid = 0;
    for (unsigned i = 0; i < 4096; ++i) solid += (o->section[2 * i] | o->section[2 * i + 1] << 8) >> 4 != 0;
    char line[96];
    snprintf(line, sizeof line, "section %d %d %u %08x %u", cx, cz, sy, crc32(o->section, sizeof o->section), solid);
    put(o, line);
    o->filled = 0;
}

static char *slurp(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "test_vox_proto: cannot open %s\n", path); exit(2); }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = malloc((size_t)n + 1);
    if (fread(b, 1, (size_t)n, f) != (size_t)n) exit(2);
    fclose(f);
    b[n] = 0;
    *len = (size_t)n;
    return b;
}

static void replay(const char *stream_path, const char *events_path)
{
    size_t n, want_len;
    uint8_t *stream = (uint8_t *)slurp(stream_path, &n);
    char *want = slurp(events_path, &want_len);
    static const unsigned sizes[] = { 1, 2, 3, 7, 0 };
    for (unsigned s = 0; s < sizeof sizes / sizeof *sizes; ++s) {
        static struct out o;
        struct vp_sink sink = { on_event, on_blocks, &o };
        static struct vp p;
        o.len = 0;
        o.filled = 0;
        vp_init(&p, &sink);
        srand(47 + s);
        for (size_t at = 0; at < n;) {
            size_t piece = sizes[s] ? sizes[s] : 1 + (size_t)rand() % 3000;
            if (piece > n - at) piece = n - at;
            vp_feed(&p, stream + at, (uint32_t)piece);
            at += piece;
        }
        int same = o.len == want_len && !memcmp(o.text, want, want_len);
        CHECK(same);
        if (!same) {
            size_t i = 0;
            while (i < o.len && i < want_len && o.text[i] == want[i]) ++i;
            size_t line = i;
            while (line && want[line - 1] != '\n') --line;
            fprintf(stderr, "%s, pieces of %u: differs at byte %zu\n  want: %.80s\n  got:  %.80s\n", stream_path,
                    sizes[s], i, want + line, o.len > line ? o.text + line : "(end)");
        }
        CHECK(!p.in_packet);                            /* the stream ends between packets */
    }
    printf("test_vox_proto: %s: %zu bytes, %zu event bytes\n", stream_path, n, want_len);
    free(stream);
    free(want);
}

static void be64(uint8_t *b, double d)
{
    uint64_t v;
    memcpy(&v, &d, 8);
    for (int i = 0; i < 8; ++i) b[i] = (uint8_t)(v >> (56 - 8 * i));
}

static void be32f(uint8_t *b, float f)
{
    uint32_t v;
    memcpy(&v, &f, 4);
    for (int i = 0; i < 4; ++i) b[i] = (uint8_t)(v >> (24 - 8 * i));
}

static void numbers(void)
{
    static const struct { double d; int32_t want; } fix[] = {
        { 0.0, 0 }, { -0.0, 0 }, { 1.0, 256 }, { -1.0, -256 }, { 0.5, 128 }, { -0.5, -128 },
        { 1.0 / 512, 0 }, { -1.0 / 512, -1 }, { 1e-300, 0 }, { -1e-300, -1 }, { 4.9e-324, 0 }, { -4.9e-324, -1 },
        { 1306.5, 334464 }, { -791.5, -202624 }, { 8388607.99609375, 2147483647 }, { -8388608.0, INT32_MIN },
        { 1e20, INT32_MAX }, { -1e20, INT32_MIN }, { 63.0625, 16144 }, { -1234.71875, -316088 },
    };
    uint8_t b[8];
    for (unsigned i = 0; i < sizeof fix / sizeof *fix; ++i) {
        be64(b, fix[i].d);
        CHECK_EQ_INT(vp_f64_fix8(b), fix[i].want);
    }
    static const struct { float deg; uint16_t want; } ang[] = {
        { 0.0f, 0 }, { -0.0f, 0 }, { 90.0f, 16384 }, { -90.0f, 49152 }, { 180.0f, 32768 }, { 360.0f, 0 },
        { 720.25f, 45 }, { -0.001f, 65535 }, { 1e-30f, 0 }, { -1e-30f, 65535 }, { 359.99f, 65534 },
        { 1e9f, 50972 }, { -1e9f, 14563 },
    };
    for (unsigned i = 0; i < sizeof ang / sizeof *ang; ++i) {
        be32f(b, ang[i].deg);
        CHECK_EQ_INT(vp_f32_angle(b), ang[i].want);
    }
}

int main(int argc, char **argv)
{
    numbers();
    CHECK(chunk_coord_ok(0) && chunk_coord_ok(INT16_MIN) && chunk_coord_ok(INT16_MAX));
    CHECK(!chunk_coord_ok(INT16_MIN - 1) && !chunk_coord_ok(INT16_MAX + 1));
    CHECK(varint_byte_ok(28, 0) && varint_byte_ok(28, 15));
    CHECK(!varint_byte_ok(28, 16));
    CHECK(varint_byte_ok(21, 255));
    for (int i = 1; i + 1 < argc; i += 2) replay(argv[i], argv[i + 1]);
    return check_summary("test_vox_proto");
}
