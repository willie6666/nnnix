/* SPDX-License-Identifier: GPL-3.0-or-later */
/* vox: a Minecraft 1.8 (protocol 47) client for a server in offline mode
 * without compression (docs/MINECRAFT_PLAN.md). It walks, jumps, breaks and
 * places blocks, and shows the world in 3D on the LCD.
 *
 *   vox [-a SECONDS] [IP [PORT [NAME]]]   no IP: /etc/vox's first line, "IP [PORT [NAME]]"
 *
 * -a: autopilot, to test without hands: walks, turns, jumps, breaks and
 * places by itself for SECONDS, looking a little down. Each run ends with a
 * line in /home/vox.log (and on the console).
 *
 * Keypad: 2/8 forward and back, 4/6 turn, 7/9 step sideways, 5 jump,
 * 3 break, 1 place stone; VR1 looks up and down; SW_INT ends. A keyboard:
 * arrows or WASD, [ and ] step sideways, Space jumps, = breaks, Page Down
 * places, Esc or q ends. A mouse looks around; its left button breaks, the
 * right one places. Walking into a step one block high jumps onto it. */
#include "game.h"
#include "vox_proto.h"
#include "vox_render.h"
#include "vox_store.h"
#include "vox_world.h"
#include "../lib/fmt.h"
#include "../lib/stdio.h"
#include "../lib/string.h"
#include "../lib/sys.h"

enum { DIG = GAME_LOUDER, PLACE = GAME_PAGE, SIDE_L = GAME_SLOWER, SIDE_R = GAME_FASTER };   /* game.h's keys */
#define HALF 1229                        /* the player's box: 0.6 wide, 1.8 high; eyes at 1.62 (Q12) */
#define HEIGHT 7373
#define EYE 6636
#define STONE 1
/* The steepest looks (slopes, Q12): up, the lowest row still meets the
 * ground within about 8 blocks; down, about 30 degrees. */
#define LOOK_UP 1000
#define LOOK_DOWN 2400
enum { OWE_STONE = 1, OWE_KEEPALIVE = 2, OWE_MOVE = 4, OWE_FOLLOW = 8 };

static struct vp vp;
static struct vw world;
static int sock = -1;
/* rx: the server's bytes; between them the packets sent (all short), the
 * column files' buffer (vox_store.h), and text before and after playing. */
static uint8_t rx[128];
#define tx rx
static unsigned txn;
static struct {
    int32_t pos[3], vy, shear;           /* feet, Q12; the look's slope */
    uint16_t yaw;
    uint8_t placed, ground, on_ground, owe, bumped, buttons;
    int16_t knob;                        /* VR1 where it last took effect */
    uint32_t keepalive;
    const char *end;                     /* why it ended */
    uint32_t bytes, columns, frames, auto_ms;
    uint32_t draw_ms, net_ms, keep_ms, moves, move_ms;    /* where the time went (keep: the column files) */
} me;

static void put(unsigned b) { tx[txn++] = (uint8_t)b; }

static void put_varint(uint32_t v)
{
    for (; v >= 0x80u; v >>= 7) put(v | 0x80u);
    put(v);
}

static void put_be(uint32_t v, int n)
{
    while (n--) put(v >> (8 * n));
}

static void put_string(const char *s)
{
    put(strlen(s));
    while (*s) put((uint8_t)*s++);
}

/* q / 2^scale as an IEEE 754 double (wide) or float. */
static void put_real(int32_t q, int scale, int wide)
{
    uint32_t m = q < 0 ? 0u - (uint32_t)q : (uint32_t)q, hi = 0, lo = 0;
    if (m) {
        int e = 31;
        while (!(m >> e)) --e;
        if (wide) {
            hi = (uint32_t)(1023 + e - scale) << 20 | ((e >= 20 ? m >> (e - 20) : m << (20 - e)) & 0xfffffu);
            lo = e > 20 ? m << (52 - e) : 0;
        } else {
            hi = (uint32_t)(127 + e - scale) << 23 | ((e >= 23 ? m >> (e - 23) : m << (23 - e)) & 0x7fffffu);
        }
        if (q < 0) hi |= 0x80000000u;
    }
    put_be(hi, 4);
    if (wide) put_be(lo, 4);
}

static void put_position(const int32_t b[3])
{
    put_be((uint32_t)b[0] << 6 | ((uint32_t)b[1] >> 6 & 0x3fu), 4);
    put_be((uint32_t)b[1] << 26 | ((uint32_t)b[2] & 0x3ffffffu), 4);
}

static void put_stone(void)
{
    put_be(STONE, 2);
    put(64);
    put_be(0, 2);
    put(0);                              /* no NBT */
}

static void begin(unsigned id)
{
    txn = 1;                             /* tx[0]: the length, all packets are short */
    put(id);
}

static void send(void)
{
    tx[0] = (uint8_t)(txn - 1);
    if (sys_write(sock, tx, txn) != (int)txn && !me.end) me.end = "sending failed";
}

/* Position and look (0x06): also the answer to the server's teleport. */
static void send_move(void)
{
    begin(0x06);
    put_real(me.pos[0], 12, 1);
    put_real(me.pos[1], 12, 1);
    put_real(me.pos[2], 12, 1);
    put_real(me.yaw * 45, 13, 0);                       /* 1/65536 turn in degrees */
    put_real(-me.shear * 90, 13, 0);                    /* slope 1 is about 45 degrees down */
    put(me.on_ground);
    send();
}

/* The window moved with the player: what it had written back, what it
 * moves onto loaded (vox_store.h). Called from play() itself: the kernel's
 * file calls take much of the stack (a rename, 300 bytes). 2 when it moved
 * up, down or far. */
__attribute__((noinline)) static int follow(void)
{
    int32_t x = me.pos[0] >> 12, y = me.pos[1] >> 12, z = me.pos[2] >> 12;
    int m = vw_moves(&world, x, y, z);
    if (!m) return 0;
    uint32_t t = sys_uptime();
    vs_save(&world, rx);
    unsigned columns = VW_ALL;
    if (m == 2) vw_reset(&world, x, y, z);
    else columns = vw_follow(&world, x, z);
    vs_load(&world, columns, rx);
    me.move_ms += sys_uptime() - t;
    me.moves++;
    return m;
}

__attribute__((noinline)) static void teleport(const struct vp_event *e)
{
    for (int a = 0; a < 3; ++a) me.pos[a] = (e->v[5] >> a & 1 ? me.pos[a] : 0) + e->v[a] * 16;
    me.yaw = (uint16_t)((e->v[5] & 8 ? me.yaw : 0) + e->v[3]);
    me.vy = 0;
    if (!me.placed) {                                   /* nothing kept yet: the columns follow */
        vw_reset(&world, me.pos[0] >> 12, me.pos[1] >> 12, me.pos[2] >> 12);
        me.ground = 0;
    }
    me.placed = 1;
    me.owe |= OWE_MOVE | OWE_FOLLOW;
}

/* A block changed: in the window, and its column to be written back. */
static void change(int32_t x, int32_t y, int32_t z, unsigned cls)
{
    vw_set(&world, x, y, z, cls);
    vs_dirty(&world, x, z);
}

/* What the server's packets asked for. Not sent from inside the reader: a
 * program's system calls run on its own stack, and the socket's on top of the
 * reader's would not fit. */
static void answer(void)
{
    if (me.owe & OWE_STONE) {                           /* stone in the first hotbar slot (creative) */
        begin(0x10);
        put_be(36, 2);
        put_stone();
        send();
    }
    if (me.owe & OWE_KEEPALIVE) {
        begin(0x00);
        put_varint(me.keepalive);
        send();
    }
    if (me.owe & OWE_MOVE) send_move();
    me.owe &= OWE_FOLLOW;                               /* for play() */
}

static void on_event(void *ctx, const struct vp_event *e)
{
    (void)ctx;
    const int32_t *v = e->v;
    switch (e->type) {
    case VP_JOIN: me.owe |= OWE_STONE; break;
    case VP_KEEPALIVE:
        me.owe |= OWE_KEEPALIVE;
        me.keepalive = (uint32_t)v[0];
        break;
    case VP_POSITION: teleport(e); break;
    case VP_COLUMN:
        me.columns++;
        vw_column(&world, v[0], v[1], v[3]);
        vs_column(v[0], v[1], (unsigned)v[2], v[3]);
        if (!v[3])                                      /* some sections only: kept as a change */
            for (int32_t z = v[1] * 16; z < v[1] * 16 + 16; z += 8)
                for (int32_t x = v[0] * 16; x < v[0] * 16 + 16; x += 8) vs_dirty(&world, x, z);
        if (me.placed && v[0] == me.pos[0] >> 16 && v[1] == me.pos[2] >> 16) me.ground = 1;
        break;
    case VP_UNLOAD: vs_unload(v[0], v[1]); break;
    case VP_BLOCK: change(v[0], v[1], v[2], vw_class((unsigned)v[3])); break;
    case VP_KICK: me.end = "kicked by the server"; break;
    case VP_FATAL: me.end = v[0] == 1 ? "the server is in online mode" : v[0] == 2 ? "the server compresses" : "bad stream"; break;
    }
}

static void on_blocks(void *ctx, int32_t cx, int32_t cz, unsigned sy, unsigned index, const uint8_t *le, unsigned count)
{
    (void)ctx;
    vw_blocks(&world, cx, cz, sy, index, le, count);
    vs_blocks(cx, cz, le, count);
}

static const struct vp_sink sink = { on_event, on_blocks, 0 };

/* Is any solid block in the player's box with its feet at p? */
static int blocked(const int32_t p[3])
{
    for (int32_t y = p[1] >> 12; y <= (p[1] + HEIGHT - 1) >> 12; ++y)
        for (int32_t z = (p[2] - HALF) >> 12; z <= (p[2] + HALF - 1) >> 12; ++z)
            for (int32_t x = (p[0] - HALF) >> 12; x <= (p[0] + HALF - 1) >> 12; ++x) {
                unsigned c = vw_get(&world, x, y, z);
                if (c == VW_DARK || c == VW_LIGHT) return 1;
            }
    return 0;
}

/* Along axis a by d (less than a block), stopping against a block. */
static void move(int a, int32_t d)
{
    int32_t p[3] = { me.pos[0], me.pos[1], me.pos[2] };
    p[a] += d;
    if (!d) return;
    if (!blocked(p) || blocked(me.pos)) { me.pos[a] = p[a]; return; }   /* free, or stuck inside: let go */
    if (a != 1) me.bumped = 1;
    int32_t size = a == 1 ? HEIGHT : HALF, low = a == 1 ? 0 : HALF;
    if (d > 0) me.pos[a] = (int32_t)((uint32_t)((p[a] + size - 1) >> 12) << 12) - size;   /* against its face */
    else me.pos[a] = (int32_t)((uint32_t)(((p[a] - low) >> 12) + 1) << 12) + low;
    if (a == 1) {
        me.on_ground = d < 0;
        me.vy = 0;
    }
}

/* One game tick (50 ms), as the real client: walk 4.3 blocks/s, jump 0.42,
 * gravity 0.08 and drag 0.98 a tick. */
__attribute__((noinline)) static void tick(unsigned held)
{
    int f = !!(held & GAME_UP) - !!(held & GAME_DOWN), s = !!(held & SIDE_R) - !!(held & SIDE_L);
    me.yaw = (uint16_t)(me.yaw + 1092 * (!!(held & GAME_RIGHT) - !!(held & GAME_LEFT)));
    int32_t fx, fz;
    vr_forward(me.yaw, &fx, &fz);
    int32_t speed = f && s ? 625 : 884, vx = (f * fx - s * fz) * speed >> 12, vz = (f * fz + s * fx) * speed >> 12;
    if (!me.ground) return;                             /* nothing to stand on yet */
    if ((held & GAME_A || me.bumped) && me.on_ground) me.vy = 1720;   /* jumps, also up a step walked into */
    if (me.vy < -3600) me.vy = -3600;                   /* less than a block a tick */
    me.on_ground = me.bumped = 0;
    move(1, me.vy);
    move(0, vx);
    move(2, vz);
    me.vy = (me.vy - 328) * 4014 >> 12;
}

/* The block under the crosshair, within reach. */
static int aim(struct vw_hit *h)
{
    int32_t fx, fz, eye[3] = { me.pos[0], me.pos[1] + EYE, me.pos[2] };
    vr_forward(me.yaw, &fx, &fz);
    struct vw_ray r = { { fx, me.shear, fz }, { vw_inv(fx), vw_inv(me.shear), vw_inv(fz) }, 5 << 12 };
    return vw_cast(&world, eye, &r, h);
}

__attribute__((noinline)) static void use(unsigned pressed)
{
    struct vw_hit h;
    if (!(pressed & (DIG | PLACE)) || !aim(&h)) return;
    unsigned face = (h.axis == 1 ? 0u : h.axis == 2 ? 2u : 4u) + (h.step < 0);
    if (pressed & DIG) {                                /* creative: broken at once */
        begin(0x07);
        put(0);
        put_position(h.b);
        put(face);
        send();
        change(h.b[0], h.b[1], h.b[2], VW_AIR);
        return;
    }
    int32_t b[3] = { h.b[0], h.b[1], h.b[2] };
    b[h.axis] -= h.step;
    vw_set(&world, b[0], b[1], b[2], VW_DARK);
    if (blocked(me.pos)) { vw_set(&world, b[0], b[1], b[2], VW_AIR); return; }   /* not inside the player */
    vs_dirty(&world, b[0], b[2]);
    begin(0x08);
    put_position(h.b);
    put(face);
    put_stone();
    put(8);
    put(8);
    put(8);
    send();
}

static void screen(const char *line1, const char *line2)
{
    game_clear();
    game_big(-1, 20, "vox");
    game_text(-1, 34, line1);
    if (line2) game_text(-1, 42, line2);
    game_show_until(sys_uptime());
}

__attribute__((noinline)) static void hud(uint32_t fps10)
{
    char s[40];
    nn_snprintf(s, sizeof s, "%d %d %d %u.%u", (int)(me.pos[0] >> 12), (int)(me.pos[1] >> 12),
                (int)(me.pos[2] >> 12), (unsigned)(fps10 / 10), (unsigned)(fps10 % 10));
    game_fill(0, 0, (int)strlen(s) * 4 + 1, 7, 0);
    game_text(1, 1, s);
}

/* Bytes from the server, for at most MS. 0 when it closed. */
static int receive(uint32_t ms)
{
    uint32_t start = sys_uptime();
    struct nn_sockinfo i;
    do {
        if (sys_sockinfo(sock, &i)) return 0;
        if (!i.rx) return i.state == NN_SS_ESTABLISHED;
        int n = sys_read(sock, rx, i.rx < sizeof rx ? i.rx : sizeof rx);
        if (n <= 0) return 0;
        me.bytes += (uint32_t)n;
        vp_feed(&vp, rx, (uint32_t)n);
        uint32_t t = sys_uptime();
        vs_flush(&world, rx);
        me.keep_ms += sys_uptime() - t;
        answer();
    } while (!me.end && sys_uptime() - start < ms);
    return 1;
}

/* Looking: the mouse turns and tilts; VR1 tilts when it is turned (its
 * middle is level), so a knob left anywhere does not hold the view. Mouse
 * buttons: left breaks, right places (not the jump game.c makes them). */
__attribute__((noinline)) static void look(unsigned *pressed, unsigned *held)
{
    int k = game_knob(), dx = game_mouse_dx(), dy = game_mouse_dy();
    unsigned b = game_mouse_buttons(), down = b & ~(unsigned)me.buttons;
    if (b) *held &= ~(unsigned)GAME_A;
    *pressed |= (down & NN_MOUSE_LEFT ? DIG : 0) | (down & NN_MOUSE_RIGHT ? PLACE : 0);
    me.buttons = (uint8_t)b;
    me.yaw = (uint16_t)(me.yaw + dx * 96);
    me.shear -= dy * 24;
    if (k >= 0 && (me.knob < 0 || k - me.knob > 48 || me.knob - k > 48)) {
        if (me.knob >= 0) me.shear = (k - 2048) * (k > 2048 ? LOOK_UP : LOOK_DOWN) / 2048;
        me.knob = (int16_t)k;
    }
    if (me.auto_ms) me.shear = -LOOK_DOWN;
    if (me.shear > LOOK_UP) me.shear = LOOK_UP;
    if (me.shear < -LOOK_DOWN) me.shear = -LOOK_DOWN;
}

__attribute__((noinline)) static void loading(void)
{
    char line[32];
    nn_snprintf(line, sizeof line, "%u columns, %u KiB", (unsigned)me.columns, (unsigned)(me.bytes >> 10));
    screen(me.placed ? "loading the world" : "joining", line);
}

static void play(void)
{
    uint32_t start = sys_uptime(), last = start, shown = last, frames = 0, fps10 = 0, idle = 0, beat = 0;
    for (;;) {
        unsigned pressed = game_pressed(), held = game_held();
        if (pressed & GAME_QUIT) break;
        if (me.auto_ms && me.ground) {                  /* autopilot: a square walk, a jump, a block */
            uint32_t t = sys_uptime() - start;
            if (t > me.auto_ms) { me.end = "autopilot done"; break; }
            held = GAME_UP | (t % 4000 < 400 ? GAME_RIGHT : 0) | (t % 3000 < 100 ? GAME_A : 0);
            if (t / 2500 != beat) { beat = t / 2500; pressed |= beat & 1 ? DIG : PLACE; }
        }
        uint32_t t1 = sys_uptime();
        int got = receive(me.ground ? 150 : 400);      /* a frame takes about 200 ms; joining, more for the columns */
        me.net_ms += sys_uptime() - t1;
        if (!got) { if (!me.end) me.end = "the server closed the connection"; }
        if (me.end) break;
        if (me.owe & OWE_FOLLOW) {                      /* teleported */
            me.owe = 0;
            if (follow() == 2 && !vs_known(me.pos[0] >> 16, me.pos[2] >> 16)) me.ground = 0;   /* far: wait for its column */
        }
        look(&pressed, &held);
        uint32_t now = sys_uptime();
        if (now - last > 1000) last = now - 50;          /* fell behind: skip, do not race */
        for (; now - last >= 50; last += 50) {
            int32_t was[4] = { me.pos[0], me.pos[1], me.pos[2], me.yaw + me.shear * 7 };
            tick(held);
            if (!me.placed) continue;
            if (me.ground) follow();
            if (was[0] != me.pos[0] || was[1] != me.pos[1] || was[2] != me.pos[2] || was[3] != me.yaw + me.shear * 7 ||
                ++idle >= 20) {
                idle = 0;
                send_move();
            }
        }
        if (!me.placed || !me.ground) {
            loading();
            continue;
        }
        use(pressed);
        int32_t eye[3] = { me.pos[0], me.pos[1] + EYE, me.pos[2] };
        uint32_t t0 = sys_uptime();
        vr_frame(game_fb(), &world, eye, me.yaw, me.shear);
        me.draw_ms += sys_uptime() - t0;
        hud(fps10);
        game_show_until(sys_uptime());
        ++me.frames;
        if (++frames == 8) {
            now = sys_uptime();
            fps10 = 80000u / (now - shown + 1);
            shown = now;
            frames = 0;
        }
    }
    vs_save(&world, rx);                                /* the files as the window has them */
}

static int parse_ip(const char *s, uint8_t ip[4])
{
    for (int i = 0; i < 4; ++i) {
        unsigned v = 0, digits = 0;
        while (*s >= '0' && *s <= '9' && digits < 3) {
            v = v * 10u + (unsigned)(*s++ - '0');
            ++digits;
        }
        if (!digits || v > 255 || *s != (i < 3 ? '.' : 0)) return -1;
        ip[i] = (uint8_t)v;
        if (i < 3) ++s;
    }
    return 0;
}

/* /etc/vox's first line split into words, in place. */
static int config(char *buf, unsigned size, char **word)
{
    int fd = sys_open("/etc/vox", O_RDONLY), n = 0, len;
    if (fd < 0) return 0;
    len = sys_read(fd, buf, size - 1);
    sys_close(fd);
    if (len < 0) return 0;
    buf[len] = 0;
    for (char *p = buf; *p && *p != '\n' && n < 3;) {
        while (*p == ' ') *p++ = 0;
        if (!*p || *p == '\n') break;
        word[n++] = p;
        while (*p && *p != ' ' && *p != '\n') ++p;
        if (*p == '\n') *p = 0;
    }
    return n;
}

static int connect(const struct nn_sockaddr *a)
{
    sock = sys_socket(NN_SOCK_TCP);
    if (sock < 0 || sys_connect(sock, a)) return -1;
    struct nn_sockinfo i;
    for (uint32_t start = sys_uptime(); sys_uptime() - start < 5000;) {
        if (sys_sockinfo(sock, &i)) return -1;
        if (i.state == NN_SS_ESTABLISHED) return 0;
        if (i.state == NN_SS_CLOSED) return -1;
        game_wait_until(sys_uptime() + 20);
        if (game_pressed() & GAME_QUIT) return -1;
    }
    return -1;
}

int cmd_vox(int argc, char **argv)
{
    char *buf = (char *)rx, *word[3] = { 0, "25565", "nnnix" }, host[16], name[VP_NAME_MAX + 1];
    if (argc > 2 && !strcmp(argv[1], "-a")) {
        for (const char *s = argv[2]; *s >= '0' && *s <= '9' && me.auto_ms < 3600000u; ++s)
            me.auto_ms = me.auto_ms * 10u + (unsigned)(*s - '0') * 1000u;
        argc -= 2;
        argv += 2;
    }
    int n = argc > 1 ? argc - 1 : config(buf, sizeof rx, word);
    if (argc > 1)
        for (int i = 0; i < n && i < 3; ++i) word[i] = argv[i + 1];
    struct nn_sockaddr addr = { .port = 0 };
    unsigned port = 0;
    for (const char *s = word[1]; *s >= '0' && *s <= '9' && port < 65536u; ++s) port = port * 10u + (unsigned)(*s - '0');
    if (!n || n > 3 || parse_ip(word[0], addr.ip) || !port || port > 65535u || strlen(word[2]) > VP_NAME_MAX) {
        printf("usage: vox [-a SECONDS] [IP [PORT [NAME]]]   (no IP: /etc/vox has \"IP [PORT [NAME]]\")\n");
        return 2;
    }
    addr.port = (uint16_t)port;
    nn_snprintf(host, sizeof host, "%u.%u.%u.%u", addr.ip[0], addr.ip[1], addr.ip[2], addr.ip[3]);
    strcpy(name, word[2]);                              /* out of rx, where the packets are made */
    if (game_open("vox")) return 1;
    uint32_t began = sys_uptime();
    game_pad_map(1, PLACE);
    game_pad_map(7, SIDE_L);
    game_pad_map(9, SIDE_R);
    me.knob = -1;
    screen("connecting to", host);
    vs_init();
    vp_init(&vp, &sink);
    if (connect(&addr)) me.end = "could not connect";
    else {
        begin(0x00);                                    /* Handshake: protocol 47, then login */
        put_varint(47);
        put_string(host);
        put_be(port, 2);
        put(2);
        send();
        begin(0x00);                                    /* Login Start */
        put_string(name);
        send();
        play();
    }
    if (sock >= 0) sys_close(sock);
    game_close();
    uint32_t took = sys_uptime() - began;
    char *line = (char *)rx;
    int fd = sys_open("/home/vox.log", O_WRONLY | O_CREAT | O_APPEND);
    for (int i = 0; i < 2; ++i) {                       /* the run, then where its time went */
        int len = i ? nn_snprintf(line, sizeof rx, "vox: ms drawing %u, network %u, files %u, %u window moves %u\n",
                                  (unsigned)me.draw_ms, (unsigned)me.net_ms, (unsigned)me.keep_ms, (unsigned)me.moves,
                                  (unsigned)me.move_ms)
                    : nn_snprintf(line, sizeof rx, "vox: %s; %u KiB, %u columns, %u frames in %u s, %u.%u/s\n",
                                  me.end ? me.end : "ended", (unsigned)(me.bytes >> 10), (unsigned)me.columns,
                                  (unsigned)me.frames, (unsigned)(took / 1000u), (unsigned)(me.frames * 1000u / (took + 1)),
                                  (unsigned)(me.frames * 10000u / (took + 1) % 10));
        printf("%s", line);
        if (fd >= 0) sys_write(fd, line, (size_t)len);
    }
    if (fd >= 0) sys_close(fd);
    return me.end && strcmp(me.end, "autopilot done") ? 1 : 0;
}
