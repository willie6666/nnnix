/* SPDX-License-Identifier: GPL-3.0-or-later */
/* vox: a Minecraft 1.8 (protocol 47) client for a server in offline mode
 * without compression (docs/VOX.md). It walks, jumps, breaks and
 * places blocks, and shows the world in 3D on the LCD in four shades of gray.
 *
 *   vox [-q] [IP [PORT [NAME]]]   no address: voxsetup asks for it
 *
 * -q: start at full detail. The end of a session goes to /home/vox.log and
 * the console.
 *
 * Keypad: 2/8 walk, 4/6 turn, 5 jump/confirm, 3 mine (hold), 1 use,
 * 7 pack, 9 next slot. Keyboard: WASD walk and step aside, arrows turn,
 * E pack, T chat, 1..9 select or swap.
 * See docs/USER_ENV.md for the rest of the controls. */
#include "game.h"
#include "vox_dig.h"
#include "vox_proto.h"
#include "vox_render.h"
#include "vox_store.h"
#include "vox_world.h"
#include "../lib/fmt.h"
#include "../lib/stdio.h"
#include "../lib/string.h"
#include "../lib/sys.h"
#define NNGRAY4_FAST_TICKS
#include "nngray4.h"

enum { DIG = GAME_LOUDER, PLACE = GAME_PAGE, SIDE_L = GAME_SLOWER, SIDE_R = GAME_FASTER };   /* game.h's keys */
#define HALF 1229                        /* the player's box: 0.6 wide, 1.8 high; eyes at 1.62 (Q12) */
#define HEIGHT 7373
#define EYE 6636
/* The steepest look up or down, 1/65536 turn: 88.6 degrees. */
#define LOOK_MAX 16128
enum { OWE_BAR = 64, OWE_SEG = 1, OWE_ACK = 16, OWE_CHAT = 32, OWE_KEEPALIVE = 2, OWE_MOVE = 4, OWE_FOLLOW = 8 };

static struct vp vp;
static struct vw world;
static int sock = -1;
/* rx: the server's bytes; between them the packets sent (all short), the
 * column files' buffer (vox_store.h), a single LCD page, and log text. */
static uint8_t rx[128];
/* In detail builds, share the recurring RX address and fixed font argument
 * instead of loading them at each HUD, menu and inventory call site. */
__attribute__((noinline)) static void vox_text(int x, const char *str)
{
    game_page_text(rx, x, str, 0);
}
_Static_assert(sizeof rx == GAME_W, "one page fits rx");
#define tx rx
static unsigned txn;
static struct {
    int32_t pos[3], vy, pitch;           /* feet, Q12; the look up (+) or down, 1/65536 turn */
    uint16_t yaw;
    uint8_t placed, ground, on_ground, owe, half;
    uint8_t held;                        /* the server has a floor here that the window does not show */
    uint8_t count, loading;
    uint16_t ready[9];                   /* columns come, 4 each way: the server's 7 by 7 can be one off ours */
    int16_t cx, cz;
    int32_t dimension;
    int32_t step[3];                     /* the last block walked into that vox asked about; half: it is a half one */
    int16_t knob;                        /* VR1 where it last took effect */
    uint32_t keepalive;
    const char *end;                     /* why it ended */
    uint32_t bytes, columns, frames;
} me;

/* Out of line: inlined, each of the many calls loads tx's and txn's -frwpi
 * addresses again, about 280 bytes in all. hand() and at() likewise. */
__attribute__((noinline)) static void put(unsigned b) { tx[txn++] = (uint8_t)b; }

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
        /* Normalize once, then discard the leading one. */
        while (!(m >> 31)) { m <<= 1; --e; }
        m <<= 1;
        if (wide) {
            hi = (uint32_t)(1023 + e - scale) << 20 | (m >> 12);
            lo = m << 20;
        } else hi = (uint32_t)(127 + e - scale) << 23 | (m >> 9);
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

/* Window 0: output, inputs, armour, pack, belt, then the cursor at 45.
 * Keep wire byte order so the hand can be sent back without an encoder. */
struct item { uint8_t hi, lo, n, damage_hi, damage_lo; };
enum { PLAY, PACK, TYPE };
enum { TABLE = 1, FURNACE, BOX };        /* the window open: a workbench, a furnace, a chest or another box */
static struct {
    /* On Thumb-1, the hot menu fields fit small immediate offsets when
     * placed before the slot and chat buffers. This is private RAM only:
     * the layout never goes on the wire or into a saved file. */
    uint16_t prop[4];                    /* a furnace's: fire left, fire in all, cooked, to cook */
    uint8_t kind, size, top;             /* the window's: its own slots, the first row shown */
    uint8_t mode, page, selected, cursor, hp, food, seg, pending, face, len, blocked, window;
    uint8_t asked;                       /* the server has not said yet what the block mined is */
    uint8_t slow;                        /* the LEDs show the time off the ground, 5 times as long */
    uint8_t gone[6];                     /* mined before the server said what they were: gone_key(), 0 free */
    uint16_t action, reject;
    int32_t block[3];
    uint32_t notice, dug, need;          /* mining since, and how long it takes standing (~0: not known, or never) */
    char line[3][32], edit[64];
    struct item slot[55];      /* 46..54: 3x3 workbench; 46..48: a furnace's input, fuel and result */
} ui;

/* The view in four shades: screen pages 1-6 as 64 columns of two pixels,
 * 2 bits a pixel (see pump()). A chest's items (cursor 64 on) use the same
 * memory: while a window is open the view is not shown, and it is drawn
 * again before it is. */
#define VIEW_PAIRS 7
static struct nn_lcdscan scan;
static uint8_t scan_ok, spare, ui_phase = 0xff;
static struct {
    union { uint8_t view[VIEW_PAIRS][2][64]; struct item box[54]; };
    /* Only unshaded ink and text. Allocate after the server editor exits. */
    uint8_t belt[128];
    char hand[16], fps[8];
} *big;
#define view (big->view)
static struct {
    uint32_t next;
    uint8_t phase,
        ui, title;     /* pages: bit i, page i shows the view; ui: a text page; title: the loading screen */
    uint8_t belt_valid;                  /* cached hand text and item pixels */
} gray;
#define GRAY_PAGES scan.pages

__attribute__((noinline)) static struct item *hand(void) { return &ui.slot[36 + ui.selected]; }
/* The item at cursor K: window 0's 0..45, a workbench's or furnace's 46.., a box's 64.. */
__attribute__((noinline)) static struct item *at(unsigned k) { return k >= 64 ? &big->box[k - 64] : &ui.slot[k]; }
static unsigned item_id(const struct item *s) { return s->hi * 256u + s->lo; }

/* The held item: 1 pickaxe, 2 axe, 3 shovel, 0 none of these. *MATERIAL: 0
 * wood, stone, iron, diamond, gold. */
__attribute__((noinline)) static unsigned hand_tool(unsigned *material)
{
    static const uint16_t tools[] = { 269, 273, 256, 277, 284 };   /* the shovels; pickaxe and axe follow each */
    unsigned item = hand()->n ? item_id(hand()) : 0;
    for (unsigned i = 0; i < 5; ++i)
        if (item - tools[i] < 3) {
            *material = i;
            return item - tools[i] ? item - tools[i] : 3;
        }
    return 0;
}

/* How long mining the block WORD (id << 4 | meta) takes with the held item
 * standing, in ms, as the server counts it (tools/voxdig.py); ~0: never. */
__attribute__((noinline)) static uint32_t dig_time(unsigned word)
{
    unsigned id = word >> 4, b = id < DIG_IDS ? dig_block[id] : 0, h = dig_hard[b & 31];
    unsigned i, kind = hand_tool(&i), speed = 1, tier = 0, need = 0;
    if (h == 0xffff) return ~0u;
    if (kind) {
        speed = i == 4 ? 12 : 2 + 2 * i;
        tier = i == 4 ? 0 : i;
    }
    for (i = 0; i < sizeof dig_tier / sizeof dig_tier[0]; ++i)
        if (dig_tier[i] >> 2 == id) need = dig_tier[i] & 3;
    if (kind != (b >> 5 & 3)) kind = 0, speed = 1;
    /* Damage a tick: speed / hardness / 30, or / 100 without the tool it needs. */
    uint32_t ticks = (h * (!(b & 128) || (kind && tier >= need) ? 3u : 10u) + 2 * speed - 1) / (2 * speed);
    return ticks * 50u;
}

/* The server counts by where the player is when it is done, not at the start. */
static uint32_t dig_need(void) { return ui.need > ~0u / 5u ? ~0u : me.on_ground ? ui.need : ui.need * 5u; }

static void put_item(const struct item *s)
{
    if (!s->n) { put_be(0xffff, 2); return; }
    for (unsigned i = 0; i < sizeof *s; ++i) put(((const uint8_t *)s)[i]);
    put(0);
}

/* Collect plain components, including "with" and "extra" text. The LCD
 * font is ASCII. Ignore translation keys, style fields and escape codes. */
static void chat(const char *s, int n)
{
    char msg[94];
    unsigned pos = 0;
    int text = n && s[0] == '"';
    for (int i = 0; i < n && pos < sizeof msg - 1; ++i) {
        if (s[i] != '"') continue;
        int prev = i - 1;
        while (prev >= 0 && s[prev] == ' ') --prev;
        int start = ++i, out = text || prev < 0 || s[prev] == '[' || s[prev] == ',';
        /* A comma also precedes object keys. Discard those after scanning. */
        unsigned before = pos;
        if (out && pos && msg[pos - 1] != ' ') msg[pos++] = ' ';
        for (; i < n && s[i] != '"'; ++i) {
            unsigned c = (uint8_t)s[i];
            if (c == '\\' && ++i < n) {
                c = (uint8_t)s[i];
                if (c == 'u') { i += 4; c = '?'; }
                if (c == 'n') c = ' ';
            }
            if (out && pos < sizeof msg - 1 && (c & 192) != 128)
                msg[pos++] = c >= 32 && c < 127 ? (char)c : '?';
        }
        int j = i + 1;
        while (j < n && s[j] == ' ') ++j;
        int key = j < n && s[j] == ':';
        if (key || i == start) pos = before;
        text = key && i - start == 4 && !memcmp(s + start, "text", 4);
    }
    if (!pos) return;
    for (unsigned i = 0; i < pos; i += 31) {
        unsigned k = pos - i > 31 ? 31 : pos - i;
        memmove(ui.line, ui.line[1], 64);
        memcpy(ui.line[2], msg + i, k);
        ui.line[2][k] = 0;
    }
    me.owe |= OWE_CHAT;
}

/* The callbacks must not call into the kernel while vp_feed owns rx. */
/* Keep the non-rendering packet handler out of the event dispatcher. */
__attribute__((noinline))
static void update(int id, const uint8_t *b, unsigned n)
{
    if (id == 6 && n >= 9) {
        unsigned exp = b[0] * 2u + (b[1] >> 7);
        unsigned m = 128u + (b[1] & 127u);
        ui.hp = exp >= 134 ? 0 : exp < 127 ? !!(b[0] | b[1] | b[2] | b[3]) :
                1 + ((m - !(b[2] | b[3])) >> (134 - exp));
        if (ui.hp > 99) ui.hp = 99;
        ui.food = b[4] > 20 ? 20 : b[4];
        me.owe |= OWE_SEG;
    } else if (id == 9 && n && b[0] < 9) {
        ui.selected = b[0];
        gray.belt_valid = 0;
    } else if (id == 0x2b && n >= 5 && b[0] == 3) ui.mode = b[1] == 0x3f && b[2] == 0x80;
    else if (id == 0x2d && n >= 4 && b[1] < 64 && b[0]) {
        /* Window id, type, title (chat JSON), its own slots. A workbench
         * and a furnace have their own pages; any other box is rows of 9. */
        unsigned len = b[1], i = 2 + len, title = i < n ? b[i] : 0;
        if (title & 128) title = (title & 127) | (i + 1 < n ? b[++i] : 0u) << 7;
        i += 1 + title;
        unsigned slots = i < n ? b[i] : 0, kind = len == 24 && !memcmp(b + 2, "minecraft:crafting_table", 24) ? TABLE :
                         len == 17 && !memcmp(b + 2, "minecraft:furnace", 17) ? FURNACE : slots && slots <= 54 ? BOX : 0;
        if (!kind) return;
        ui.window = b[0];
        ui.kind = (uint8_t)kind;
        ui.size = (uint8_t)(kind == TABLE ? 10 : kind == FURNACE ? 3 : slots);
        ui.page = PACK;
        ui.cursor = kind == TABLE ? 9 : kind == FURNACE ? 46 : 64;
        ui.pending = ui.top = 0;
        memset(ui.prop, 0, sizeof ui.prop);
        if (kind == BOX) { GRAY_PAGES = 0; memset(big->box, 0, sizeof big->box); }   /* the view leaves the screen first */
    } else if (id == 0x31 && n >= 5 && b[0] == ui.window && !b[1] && b[2] < 4) {   /* a furnace's fire and progress */
        ui.prop[b[2]] = (uint16_t)(b[3] * 256u + b[4]);
    } else if (id == 0x2e && n && b[0] == ui.window) {
        ui.window = ui.page = ui.pending = ui.slot[0].n = 0;
        ui.cursor = 9;
    } else if (id == 0x32 && n >= 4 && b[0] == ui.window) {
        unsigned action = b[1] * 256u + b[2];
        if (ui.action == action) ui.pending = 0;
        if (!b[3]) { ui.reject = action; me.owe |= OWE_ACK; }
    }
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

static void send_byte(unsigned id, unsigned b)
{
    begin(id);
    put(b);
    send();
}

/* Position and look (0x06): also the answer to the server's teleport. */
static void send_move(void)
{
    begin(0x06);
    for (unsigned a = 0; a < 3; ++a) put_real(me.pos[a], 12, 1);
    put_real(me.yaw * 45, 13, 0);                       /* 1/65536 turn in degrees */
    put_real(-me.pitch * 45, 13, 0);                    /* degrees, down positive */
    put(me.on_ground);
    send();
}

#define pump vox_refresh
void vox_refresh(void);
__attribute__((noinline)) static void position_action(unsigned action, const int32_t pos[3], unsigned face)
{
    begin(7);
    put(action);
    put_position(pos);
    put(face);
    send();
}

/* The window moved with the player: what it had written back, what it
 * moves onto loaded (vox_store.h). Called from play() itself: the kernel's
 * file calls take much of the stack (a rename, 300 bytes). After far
 * teleports, only re-enable physics on a fully loaded cached column. */
__attribute__((noinline)) static void follow(int teleported)
{
    int32_t x = me.pos[0] >> 12, y = me.pos[1] >> 12, z = me.pos[2] >> 12;
    if (vw_detail_move(&world, x, y, z, 0)) vs_detail_recenter();
    int m = vw_moves(&world, x, y, z);
    if (teleported) me.ground = (uint8_t)vs_cached(x >> 4, z >> 4);
    if (!m) return;
    vs_save(&world, rx);
    unsigned columns = VW_ALL;
    if (m == 2) vw_reset(&world, x, y, z);
    else columns = vw_follow(&world, x, z);
    int known = vs_load(&world, columns, rx, x >> 4, z >> 4, pump);
    if (teleported && m == 2) me.ground = (uint8_t)known;
}

static const char outside_range[] = "Position outside Vox range";

static void initial_column(const int32_t *v, int ready)
{
    if (!me.loading) return;
    unsigned x = v[0] - me.cx + 4, z = v[1] - me.cz + 4;
    if (x >= 9 || z >= 9) return;
    unsigned bit = 1u << z;
    if (!ready) {
        if (me.ready[x] & bit) { me.ready[x] ^= bit; --me.count; }
    } else if (!(me.ready[x] & bit)) {
        if (v[2] && !vs_cached(v[0], v[1])) { me.end = "World cache write failed"; return; }
        me.ready[x] |= (uint16_t)bit;
        ++me.count;
    }
}

/* A whole 7 by 7 has come, centred on our column or one beside it. */
static int view_ready(void)
{
    for (unsigned i = 0; i < 3; ++i) {
        unsigned all = ~0u;
        for (unsigned x = 0; x < 7; ++x) all &= me.ready[i + x];
        for (unsigned z = 0; z < 3; ++z)
            if ((all >> z & 127u) == 127u) return 1;
    }
    return 0;
}

static void teleport(const struct vp_event *e)
{
    int32_t pos[3];
    for (int a = 0; a < 3; ++a)
        if (!vw_teleport_q12(e->v[5] >> a & 1 ? me.pos[a] : 0, e->v[a], pos + a)) {
            me.end = outside_range;
            return;
        }
    /* Put back up where we were, less than a block above: we fell into
     * something, such as a fence whose shape is not known any more. */
    int32_t rise = pos[1] - me.pos[1];
    me.held = me.placed && !(((pos[0] ^ me.pos[0]) | (pos[2] ^ me.pos[2])) >> 12) &&
              (rise ? (uint32_t)rise < 4096u : me.held);
    memcpy(me.pos, pos, sizeof pos);
    me.yaw = (uint16_t)((e->v[5] & 8 ? me.yaw : 0) + e->v[3]);
    me.vy = 0;
    if (!me.placed
        || (me.loading && (me.cx != me.pos[0] >> 16 || me.cz != me.pos[2] >> 16))
       ) {                                             /* columns follow the initial position */
        if (!me.placed) {                               /* else follow() moves the window */
            vw_detail_move(&world, me.pos[0] >> 12, me.pos[1] >> 12, me.pos[2] >> 12, 1);
            vw_reset(&world, me.pos[0] >> 12, me.pos[1] >> 12, me.pos[2] >> 12);
        }
        memset(me.ready, 0, sizeof me.ready);
        me.cx = (int16_t)(me.pos[0] >> 16);
        me.cz = (int16_t)(me.pos[2] >> 16);
        me.count = 0;
        me.loading = 1;
        me.ground = 0;
        /* The server does not send again what came before this. */
        for (int32_t i = 0; i < 81; ++i) {
            int32_t v[3] = { me.cx + i / 9 - 4, me.cz + i % 9 - 4, 0 };
            if (vs_cached(v[0], v[1])) initial_column(v, 1);
        }
    }
    me.placed = 1;
    me.owe |= OWE_MOVE | OWE_FOLLOW;
}

/* A block changed: in the window, and its column to be written back. */
static void change(int32_t x, int32_t y, int32_t z, unsigned cls)
{
    vs_change(&world, x, y, z, cls);
    if (vw_get(&world, x, y, z) == cls) return;         /* e.g. the answer to an abort */
    vw_set(&world, x, y, z, cls);
    vs_dirty(&world, x, z);
}

#define half_block vw_step_word
static void progress(uint8_t interval)
{
    if (ui.seg) sys_write(0, &interval, 1);
}

/* The LEDs fill in the time mining still takes; one byte is 64 ms. */
static void dig_bar(void)
{
    uint32_t need = dig_need(), gone = sys_uptime() - ui.dug;
    ui.slow = !me.on_ground;
    if (!ui.dug || need == ~0u) { progress(0); return; }
    need = need > gone ? (need - gone) / 64u + 1u : 1u;
    progress((uint8_t)(need > 255u ? 255u : need));
}

/* What the server's packets asked for. Not sent from inside the reader: a
 * program's system calls run on its own stack, and the socket's on top of the
 * reader's would not fit. */
static void answer(void)
{
    if (me.owe & OWE_BAR) dig_bar();
    if (me.owe & OWE_ACK) {
        begin(0x0f); put(ui.window); put_be(ui.reject, 2); put(1); send();
    }
    if (me.owe & OWE_CHAT) ui.notice = sys_uptime() + 6000;
    if ((me.owe & OWE_SEG) && ui.seg) {
        char digits[5];
        nn_snprintf(digits, sizeof digits, "%02u%02u", (unsigned)ui.hp, (unsigned)ui.food);
        sys_write(0, digits, 4);
    }
    if (me.owe & OWE_KEEPALIVE) {
        begin(0x00);
        put_varint(me.keepalive);
        send();
    }
    if (me.owe & OWE_MOVE) send_move();
    me.owe &= OWE_FOLLOW;                               /* for play() */
}

__attribute__((noinline)) static int in_current_column(const int32_t *v)
{
    return v[0] == me.pos[0] >> 16 && v[1] == me.pos[2] >> 16;
}

/* The entry of a block that is gone here while the server's answer to the
 * abort before it is still to come, or 0. */
static uint8_t gone_key(const int32_t *v) { return (uint8_t)((v[0] + v[1] * 5 + v[2] * 25) | 128); }
static uint8_t *gone(uint8_t key)
{
    for (unsigned i = 0; i < sizeof ui.gone; ++i)
        if (ui.gone[i] == key) return ui.gone + i;
    return 0;
}

/* The block at v[0..2] is now the word v[3]. */
__attribute__((noinline)) static void block_change(const int32_t v[4])
{
    uint8_t *late = gone(gone_key(v));
    if (late) {                                         /* what it was, not that it is back */
        *late = 0;
        if (v[3]) return;
    }
    unsigned code = vw_detail_code((unsigned)v[3]);
    if (!code || vw_detail_at(&world, v[0], v[1], v[2]) != code) vs_note(v[0], v[1], v[2], code);
    vw_detail_store(&world, v[0], v[1], v[2], code);
    change(v[0], v[1], v[2], vw_class((unsigned)v[3]));
    if (!memcmp(me.step, v, sizeof me.step)) me.half = half_block((unsigned)v[3]);
    if (v[0] == me.pos[0] >> 12 && v[2] == me.pos[2] >> 12) me.held = 0;
    /* The block mined: gone, or what it is (the answer to dig()'s abort). */
    if (ui.dug && !memcmp(ui.block, v, sizeof ui.block)) {
        if (!v[3]) ui.dug = ui.asked = 0;
        else {
            uint32_t need = dig_time((unsigned)v[3]);
            if (!ui.asked) return;
            ui.asked = 0;
            memset(ui.gone, 0, sizeof ui.gone);         /* answers come in order */
            if (need == ui.need) return;                /* as guessed: the LEDs go on */
            ui.need = need;
        }
        me.owe |= OWE_BAR;
    }
}

static void on_event(void *ctx, const struct vp_event *e)
{
    (void)ctx;
    const int32_t *v = e->v;
    switch (e->type) {
    case VP_JOIN: me.dimension = v[2]; ui.mode = v[1] & 7; break;
    case VP_RESPAWN:
        if (me.dimension != v[0]) {
            me.dimension = v[0];
            vs_reset();
            vw_reset(&world, me.pos[0] >> 12, me.pos[1] >> 12, me.pos[2] >> 12);
            me.ground = me.on_ground = me.placed = me.half = 0;
            me.owe &= (uint8_t)~(OWE_MOVE | OWE_FOLLOW);
        }
        ui.mode = v[1] & 7;
        ui.hp = 20;
        me.owe |= OWE_BAR;
        ui.dug = ui.window = ui.pending = ui.asked = 0;
        memset(ui.gone, 0, sizeof ui.gone);
        ui.cursor = 9;
        break;
    case VP_CHAT: chat(e->text, v[1]); break;
    case VP_ITEM: {
        unsigned k = v[0] & 255, win = (unsigned)v[0] >> 8;
        if (win) {                                      /* the window's own slots, then the pack's 27 and the belt */
            if (win != ui.window) break;
            if (k < ui.size) k = ui.kind == BOX ? k + 64 : ui.kind == FURNACE ? k + 46 : k ? k + 45 : 0;
            else if ((k -= ui.size) < 36) k += 9;
            else break;
        } else if (k > 45) break;
        gray.belt_valid = 0;
        *at(k) = (struct item){ v[1] >> 8, v[1], v[2], v[3] >> 8, v[3] };
        break;
    }
    case VP_UI: update(v[0], (const uint8_t *)e->text, v[1]); break;
    case VP_KEEPALIVE:
        me.owe |= OWE_KEEPALIVE;
        me.keepalive = (uint32_t)v[0];
        break;
    case VP_POSITION: teleport(e); break;
    case VP_COLUMN:
        me.columns++;
        vw_column(&world, v[0], v[1], v[3]);
        if (v[3]) {
            initial_column(v, 0);
            vw_detail_clear(&world, v[0], v[1]);
        }
        else vs_detail_drop(v[0], v[1]);
        vs_column(v[0], v[1], (unsigned)v[2], v[3]);
        if (!v[3])                                      /* some sections only: kept as a change */
            for (int32_t z = v[1] * 16; z < v[1] * 16 + 16; z += 8)
                for (int32_t x = v[0] * 16; x < v[0] * 16 + 16; x += 8) vs_dirty(&world, x, z);
        /* A column spans several network budgets. Do not fall through it
         * while the higher sections are still in flight. */
        if (v[3] && in_current_column(v)) me.ground = 0;
        break;
    case VP_READY:
        if (me.placed && in_current_column(v)) me.ground = 1;
        initial_column(v, 1);
        break;
    case VP_UNLOAD:
        initial_column(v, 0);
        vw_detail_clear(&world, v[0], v[1]);
        vw_column(&world, v[0], v[1], 1);
        if (in_current_column(v)) me.ground = 0;
        vs_unload(v[0], v[1]); break;
    case VP_BLOCK: block_change(v); break;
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

/* Decorative gaps don't cut the solid collision span of a fence/gate.
 * Thin models share catalogue boxes with the ray renderer. */
__attribute__((noinline))
static int blocks_special(const int32_t p[3], int32_t x, int32_t y, int32_t z, unsigned d)
{
    unsigned state = vw_special_state(&world, x, y, z, d);
    int32_t px = p[0] - x * 4096, py = p[1] - y * 4096, pz = p[2] - z * 4096;
    struct vw_box b;
    for (unsigned i = 0; vw_special_box(state, i, 1, &b); ++i)
        if (b.hi[0] > b.lo[0] && px + HALF > b.lo[0] * 256 && px - HALF < b.hi[0] * 256 &&
            py + HEIGHT > b.lo[1] * 256 && py < b.hi[1] * 256 &&
            pz + HALF > b.lo[2] * 256 && pz - HALF < b.hi[2] * 256) return b.hi[1] * 256 - py;
    return 0;
}

/* Is any solid block in the player's box with its feet at p?
 * Detail: a hit returns the positive Q12 rise to that obstacle's top. */
static int blocked(const int32_t p[3])
{
    int32_t floor = p[1] >> 12, y0 = floor;
    /* The top half of a fence can intersect feet in the cell above it. */
    if ((p[1] & 4095) < 2048) --y0;
    for (int32_t y = y0; y <= (p[1] + HEIGHT - 1) >> 12; ++y)
        for (int32_t z = (p[2] - HALF) >> 12; z <= (p[2] + HALF - 1) >> 12; ++z)
            for (int32_t x = (p[0] - HALF) >> 12; x <= (p[0] + HALF - 1) >> 12; ++x) {
                unsigned d = vw_detail_at(&world, x, y, z);
                if (y < floor && !vw_is_fence(d) && !vw_is_gate(d)) continue;
                if (vw_is_shape(d)) {
                    int rise = blocks_special(p, x, y, z, d);
                    if (rise) return rise;
                    continue;
                }
                unsigned c = vw_get(&world, x, y, z);
                if (c == VW_DARK || c == VW_LIGHT)
                    return (y + 1) * 4096 - p[1];
            }
    return 0;
}

/* Along axis a by d (less than a block), stopping against a block. */
static void move(int a, int32_t d)
{
    int32_t p[3] = { me.pos[0], me.pos[1], me.pos[2] };
    p[a] += d;
    if (!d || !vw_pos_ok(p[a])) return;
    /* Not into a column that has not come: it would look like air. */
    if (a != 1 && !vs_cached(p[0] >> 16, p[2] >> 16) && vs_cached(me.pos[0] >> 16, me.pos[2] >> 16)) return;
    int rise = blocked(p);
    int stuck = rise && blocked(me.pos);
    /* Stuck inside a block: let go sideways and up. Not down, where nothing
     * would stop us, and the server lets who is stuck fall through too. */
    if (stuck && a == 1 && d < 0) { me.on_ground = 1; me.vy = 0; return; }
    if (!rise || stuck) { me.pos[a] = p[a]; return; }
    /* If the obstacle's top is exactly at the already-clear starting
     * position, every searched point below it is inside that obstacle. */
    if (a == 1 && d < 0 && rise == -d) { me.on_ground = 1; me.vy = 0; return; }
    if (a != 1 && me.on_ground && !ui.dug) {
        /* Lift only to an actual collision top. Another part of the
         * footprint may require a higher step, but never more than 0.6. */
        while ((p[1] += rise) - me.pos[1] <= 2457) {
            rise = blocked(p);
            if (rise) continue;
            int32_t step[3] = { me.pos[0], p[1], me.pos[2] };
            if (!blocked(step)) {
                memcpy(me.pos, p, sizeof p);
                return;
            }
            break;
        }
        p[1] = me.pos[1];
        /* The block walked into at the feet, with room above it: step onto
         * it if it is a half one. Only the server knows; it answers a dig
         * abort with the block (as dig() does). Not while mining: the abort
         * would stop it. */
        int32_t c[3] = { me.pos[0] >> 12, me.pos[1] >> 12, me.pos[2] >> 12 };
        c[a] = (d > 0 ? p[a] + HALF - 1 : p[a] - HALF) >> 12;
        p[1] += 4096;
        if (!blocked(p)
            && !vw_is_shape(vw_detail_at(&world, c[0], c[1], c[2]))
        ) {
            if (memcmp(c, me.step, sizeof c)) {
                memcpy(me.step, c, sizeof c);
                me.half = 0;
                position_action(1, c, 1);
            } else if (me.half) {
                memcpy(me.pos, p, sizeof p);
                return;
            }
        }
        p[1] -= 4096;
    }
    /* Keep the old position as the clear endpoint. This also stops at an
     * internal half-plane rather than snapping through it to a cell edge. */
    int32_t free = me.pos[a], stop = p[a];
    while (stop - free > 1 || free - stop > 1) {
        p[a] = free + (stop - free) / 2;
        if (blocked(p)) stop = p[a];
        else free = p[a];
    }
    me.pos[a] = free;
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
    int ladder = vw_is_ladder(vw_detail_at(&world, me.pos[0] >> 12, me.pos[1] >> 12, me.pos[2] >> 12));
    int32_t lx = me.pos[0], lz = me.pos[2];
    if (ladder) {
        if (held & GAME_A) me.vy = 819;       /* keypad or jump may explicitly climb */
        else if (me.vy < -614) me.vy = -614; /* sliding down is limited by the rungs */
    } else
    if ((held & GAME_A) && me.on_ground) me.vy = 1720;
    if (me.vy < -3600) me.vy = -3600;                   /* less than a block a tick */
    /* A little inside the floor: onto it. The server allows 1/16 of a block,
     * and puts back a player who sinks further, over and over. */
    int32_t up[3] = { me.pos[0], me.pos[1], me.pos[2] };
    int rise = blocked(up);
    if (rise && rise <= 2457) {
        up[1] += rise;
        if (!blocked(up)) { me.pos[1] = up[1]; me.vy = 0; }
    }
    if (me.vy > 0) me.held = 0;
    me.on_ground = me.held;
    if (me.held) me.vy = 0;
    else move(1, me.vy);
    move(0, vx);
    move(2, vz);
    if (((lx ^ me.pos[0]) | (lz ^ me.pos[2])) >> 12) me.held = 0;
    me.vy = (me.vy - 328) * 4014 >> 12;
    /* Moving into the backing block while in the ladder cell climbs,
     * matching the server's horizontal-collision climb trigger. */
    if (ladder && (me.pos[0] - lx != vx || me.pos[2] - lz != vz)) me.vy = 819;
}

_Static_assert(VP_MOB_MAX == VW_MOB_MAX, "mob slot count");
static volatile uint32_t scene_since;
static uint32_t gray_late;
static uint8_t full_quality;
static uint8_t mob_target;                          /* slot + 1, 0 is none */
static uint8_t mob_type[VP_MOB_MAX];
/* VMB1 is little-endian, as is the Cortex-M0/host target. Only the 11
 * visible glyphs fit before the heart, so skip the final 4 bytes per row. */
struct mob_preset { uint16_t width, height; char label[12]; };
static struct mob_preset mob_spec[VP_MOB_MAX];
_Static_assert(sizeof(struct mob_preset) == 16, "VMB1 prefix layout");
static const char mob_path[] = "/usr/share/vox/mobs.vmb";
static uint8_t mob_catalog;

__attribute__((noinline)) static void load_mob(unsigned slot, unsigned type)
{
    struct mob_preset *spec = &mob_spec[slot];
    if (mob_catalog) {
        int fd = sys_open(mob_path, O_RDONLY);
        if (fd >= 0) {
            int index = type <= 68 ? (int)type - 50 : type <= 101 ? (int)type - 71 : 31;
            int offset = 4 + index * 20;
            int got = sys_lseek(fd, offset, SEEK_SET) == offset && sys_read(fd, spec, sizeof *spec) == sizeof *spec;
            if (!sys_close(fd) && got && ((spec->width - 1u) | (spec->height - 1u)) < 4096) {
                spec->label[11] = 0;
                if (spec->label[0]) goto ready;
            }
        }
    }
    /* A missing/incompatible optional catalogue keeps animals playable. */
    spec->width = type == 92 ? 230 : 154;
    spec->height = type == 92 ? 333 : 461;
    memcpy(spec->label, type == 92 ? "Cow" : "Mob", 4);
ready:
    mob_type[slot] = (uint8_t)type;
}

__attribute__((noinline)) static void mobs_frame(const int32_t eye[3])
{
    vw_mob_active = 0;
    mob_target = 0;
    if (ui.page || !ui.hp) return;
    for (unsigned i = 0; i < VP_MOB_MAX; ++i) {
        const struct vp_mob *m = &vp.mob[i];
        if (!m->key) continue;
        if (mob_type[i] != m->type) load_mob(i, m->type);
        vw_mob_frame(i, m->pos, eye, mob_spec[i].width, mob_spec[i].height);
    }
}

__attribute__((noinline)) static void read_mob_catalog(void)
{
    int fd = sys_open(mob_path, O_RDONLY);
    if (fd < 0) return;
    uint32_t magic;
    int ok = sys_read(fd, &magic, 4) == 4 && magic == 0x31424d56u /* VMB1 LE */ &&
        sys_lseek(fd, 0, SEEK_END) == 644;
    if (!sys_close(fd)) mob_catalog = (uint8_t)ok;
}

/* The block under the crosshair, within reach. The actionable mob
 * comes from this same ray, so the HUD agrees with the click. */
static int aim(struct vw_hit *h, unsigned *cursor)
{
    int32_t eye[3] = { me.pos[0], me.pos[1] + EYE, me.pos[2] };
    struct vw_ray r;
    vr_look(me.yaw, me.pitch, r.d);
    for (int a = 0; a < 3; ++a) r.inv[a] = vw_inv(r.d[a]);
    r.tmax = 5 << 12;
    r.top = VW_H;
    int block = vw_cast(&world, eye, &r, h);
    if (vw_mob_active)
        mob_target = (uint8_t)(vw_mob_cast(&r, block && h->t < (3 << 12) ? h->t : (3 << 12)) >> 2);
    if (!block) return 0;
    if (cursor) {
        unsigned packed = 0;
        for (unsigned a = 0; a < 3; ++a) {
            /* Protocol 47 expects local hit coordinates in sixteenths,
             * important for placing an upper/lower slab or a stair. */
            int32_t local = ((eye[a] - h->b[a] * 4096 + (h->t * r.d[a] >> 12)) >> 8);
            packed = packed << 8 | (unsigned)(local < 0 ? 0 : local > 15 ? 15 : local);
        }
        *cursor = packed;
    }
    return 1;
}

static void dig_packet(unsigned action)
{
    position_action(action, ui.block, ui.face);
}

static int solid(int32_t x, int32_t y, int32_t z)
{
    unsigned c = vw_get(&world, x, y, z);
    return c == VW_DARK || c == VW_LIGHT;
}

/* What the block mined probably is, before the server says: its answer can
 * be behind a lot of terrain. By the exact code if the window has one, or
 * else by its place: natural ground is four blocks of soil, then stone. */
__attribute__((noinline)) static unsigned dig_guess(void)
{
    int32_t x = ui.block[0], y = ui.block[1], z = ui.block[2];
    unsigned code = vw_detail_at(&world, x, y, z), sides = 0;
    for (unsigned word = 16; code && word < DIG_IDS * 16u; ++word)
        if (vw_detail_code(word) == code) return word;
    for (unsigned i = 0; i < 5; ++i) {                  /* 4: its own column */
        int32_t nx = x + (i == 0) - (i == 1), nz = z + (i == 2) - (i == 3);
        unsigned up = 1;
        while (up < 5 && solid(nx, y + (int32_t)up, nz)) ++up;
        if (up == 5) return 1 << 4;                     /* stone */
        sides += i < 4 && solid(nx, y, nz);
    }
    if (vw_get(&world, x, y, z) == VW_LIGHT) return 2 << 4;   /* grass */
    return sides ? 3 << 4 : 17 << 4;                    /* dirt, or a trunk on its own */
}

/* 0 start, 1 cancel, 2 done. A start is preceded by a cancel: the server
 * answers it with the block, which says how long it takes to mine. */
static void dig(unsigned action)
{
    if (!action && ui.mode != 1) dig_packet(1);
    dig_packet(action);
    if (action) {
        ui.dug = 0;
        ui.asked = 0;
        progress(0);
    }
}

static int use_in_air(unsigned id)
{
    /* Item IDs >= 256 are not necessarily food/tools used in air. These
     * Java 1.8 items need the precise position and face of the block. */
#define BIT(id) (UINT32_C(1) << ((id) & 31))
    static const uint32_t target[] = {
        BIT(259) | BIT(287),
        BIT(290) | BIT(291) | BIT(292) | BIT(293) | BIT(294) | BIT(295),
        BIT(321) | BIT(323) | BIT(324) | BIT(328) | BIT(330) | BIT(331) |
        BIT(338) | BIT(342) | BIT(343) | BIT(351),
        BIT(354) | BIT(355) | BIT(356) | BIT(361) | BIT(362) | BIT(372) |
        BIT(383),
        BIT(385) | BIT(389) | BIT(390) | BIT(391) | BIT(392) | BIT(397) |
        BIT(404) | BIT(407) | BIT(408),
        BIT(416) | BIT(422) | BIT(425) | BIT(427) | BIT(428) | BIT(429) |
        BIT(430) | BIT(431),
    };
    if (id < 256) return 0;
    unsigned index = (id - 256) >> 5;
    return index >= sizeof target / sizeof *target || !(target[index] & BIT(id));
#undef BIT
}

__attribute__((noinline)) static void use(unsigned pressed, unsigned held, uint32_t now)
{
    struct vw_hit h;
    if (ui.dug && (!(held & DIG) || ui.page || !ui.hp || ui.mode == 1)) dig(1);
    unsigned acting = ((pressed | held) & DIG) | (pressed & PLACE);
    if (!(acting | vw_mob_active)) return;
    unsigned cursor = 0x080808;
    int target = aim(&h, pressed & PLACE ? &cursor : 0);
    if (!acting) return;
    if ((pressed & PLACE) && hand()->n && use_in_air(item_id(hand()))) {
        begin(8);                        /* use in air, e.g. eat */
        for (int i = 0; i < 9; ++i) put(255);
        put_item(hand());
        put_be(0, 3);
        send();
        return;
    }
    if (mob_target && ((pressed | held) & DIG)) {
        if (ui.dug) dig(1);
        if ((pressed & DIG) && !me.end) {
            send_move();               /* This click may also turn the camera. */
            if (me.end) return;         /* Never attack from an unsent pose. */
            begin(0x02);               /* Protocol 47 Use Entity */
            put_varint(vp.mob[mob_target - 1u].key - 1u);
            put(1);                    /* Attack; no hit coordinates */
            send();
        }
        return;                        /* Do not mine behind the mob while held. */
    }
    if (!target) { if (ui.dug) dig(1); return; }
    unsigned face = (h.axis == 1 ? 0u : h.axis == 2 ? 2u : 4u) + (h.step < 0);   /* the side hit, as the server numbers it */
    if ((pressed | held) & DIG) {
        if (ui.dug && memcmp(h.b, ui.block, sizeof ui.block)) dig(1);
        if (!ui.dug) {
            memcpy(ui.block, h.b, sizeof ui.block);
            ui.face = (uint8_t)face;
            dig(0);
            if (ui.mode != 1) {
                ui.dug = now;
                ui.asked = 1;
                ui.need = dig_time(dig_guess());
                dig_bar();
            }
        } else if (now - ui.dug >= dig_need()) {
            /* Gone at once, as the real client does: the server's word for
             * it can be late. It puts the block back if it does not agree;
             * told too early, it mines the rest by itself. */
            int32_t v[4] = { h.b[0], h.b[1], h.b[2], 0 };
            unsigned asked = ui.asked;
            dig(2);
            block_change(v);
            if (asked) {
                uint8_t *free = gone(0);
                if (free) *free = gone_key(v);
            }
        } else if (ui.slow == me.on_ground) dig_bar();
    } else if (pressed & PLACE) {
        begin(8);
        put_position(h.b);
        put(face);
        put_item(hand());
        put_be(cursor, 3);
        send();
    }
}

static void select_slot(unsigned k)
{
    if (ui.dug && ui.selected != k) dig(1);
    gray.belt_valid = 0;
    ui.selected = k;
    begin(9);
    put_be(k, 2);
    send();
}

/* Window 0. Mode 0 moves stacks through the cursor. Mode 2 exchanges
 * a backpack slot with a hotbar slot. A rejection triggers a full sync. */
static void click(unsigned button, unsigned mode)
{
    unsigned k = ui.cursor;
    struct item *a = at(k), *b = ui.slot + (mode ? 36 + button : 45);
    if (ui.pending || (mode && (k < 9 || (k > 44 && !ui.window) || a == b || ui.slot[45].n))) return;
    if (!k && (!a->n || b->n)) return;
    if (!a->n && !b->n) return;
    if (k >= 5 && k <= 8 && b->n && (item_id(b) < 298 || item_id(b) > 317 ||
            (item_id(b)-298) % 4 != k-5)) return;
    begin(0x0e);
    put(ui.window);
    /* The window's slot: its own first, then the pack's and the belt. */
    put_be(!ui.window || !k ? k : k >= 64 ? k - 64 : k >= 46 ? k - 45 - (ui.kind == FURNACE) : k - 9 + ui.size, 2);
    put(button);
    put_be(++ui.action, 2);
    put(mode);
    if (mode) put_be(0xffff, 2);
    else put_item(a);
    send();
    gray.belt_valid = 0;
    ui.pending = 1;
    ui.blocked = 0;
    if (!k) {
        /* Take one recipe. The server supplies the next output via Set Slot. */
        for (int i = ui.window ? 46 : 1; i <= (ui.window ? 54 : 4); ++i) if (ui.slot[i].n) --ui.slot[i].n;
    } else if (!mode) {
        if (!b->n && button) {
            memcpy(b, a, sizeof *a);
            a->n /= 2;
            b->n -= a->n;
            return;
        }
        if (b->n && (!a->n || (item_id(a) == item_id(b) && a->damage_hi == b->damage_hi &&
                               a->damage_lo == b->damage_lo))) {
            unsigned old = a->n, n = button ? 1 : b->n;
            if (old >= 64) return;
            if (n + old > 64) n = 64 - old;
            memcpy(a, b, sizeof *a);
            a->n = old + n;
            b->n -= n;
            return;
        }
    }
    struct item tmp;
    memcpy(&tmp, a, sizeof tmp);
    memcpy(a, b, sizeof tmp);
    memcpy(b, &tmp, sizeof tmp);
}

__attribute__((noinline)) static void pack_key(unsigned p)
{
    /* Spatial neighbours for result, 2x2 inputs and armour. */
    static const uint8_t nav[9][4] = {
        {4,7,2,17}, {6,2,3,3}, {1,0,4,4}, {8,4,1,13}, {3,0,2,14},
        {2,6,7,7}, {5,1,8,8}, {0,8,5,9}, {7,3,6,10}
    };
    static const uint8_t top[9] = {7,8,8,3,3,4,4,0,0};
    /* A 3x3 workbench's own slots, then its result. The pack shares
     * the usual cursor grid except when crossing its top border. */
    static const uint8_t bench[10][4] = {
        {0,47,52,49}, {46,48,53,50}, {47,0,54,51},
        {48,50,46,52}, {49,51,47,53}, {50,0,48,54},
        {51,53,49,9}, {52,54,50,9}, {53,0,51,9},
        {51,51,51,17}
    };
    static const uint8_t oven[3][4] = { {46,48,46,47}, {47,48,46,11}, {46,48,46,15} };
    static const int8_t travel[4] = {-1, 1, -9, 9};
    unsigned k = ui.cursor;
    for (unsigned d = 0; d < 4; ++d) if (p & (1u << d)) {
        switch (ui.window ? ui.kind : 0) {
        case TABLE:
            if (!k || k >= 46) { k = bench[k ? k - 46 : 9][d]; continue; }
            if (d == 2 && k < 18) { k = 52; continue; }
            break;
        case FURNACE:
            if (k >= 46) { k = oven[k - 46][d]; continue; }
            if (d == 2 && k < 18) { k = k < 14 ? 47 : 48; continue; }
            break;
        case BOX: {
            /* Rows of 9: the box's, then the pack's three and the belt. */
            unsigned n = (ui.size + 8u) / 9u, end = 9 * n;
            int i = k >= 64 ? k - 64 : end + k - 9;
            if (d < 2) {
                unsigned c = i % 9;
                i += d ? (c == 8 ? -8 : 1) : (c == 0 ? 8 : -1);
            } else {
                i += travel[d];
                if (i < 0) i += end + 36;
                else if ((unsigned)i >= end + 36) i -= end + 36;
            }
            k = (unsigned)i < end ? 64 + ((unsigned)i < ui.size ? (unsigned)i : ui.size - 1u) : (unsigned)i - end + 9;
            continue;
        }
        default: break;
        }
        if (k < 9) k = nav[k][d];
        else if (d == 2 && k < 18) k = top[k - 9];
        else {
            int i = (int)k + travel[d];
            k = (unsigned)(i < 9 ? i + 36 : i >= 45 ? i - 36 : i);
        }
    }
    ui.cursor = k;
    if (p) ui.blocked = 0;
    if (p & GAME_MOUSE_RIGHT) p |= DIG;
    if (p & PLACE) click(ui.selected, 2);
    else if (p & (GAME_A | DIG)) click(!!(p & DIG), 0);
}

__attribute__((noinline)) static int controls(unsigned *pressed, unsigned *held)
{
    unsigned p = *pressed, modal = ui.page;
    char keys[32];
    int n = game_typed(keys, sizeof keys);
    if (!ui.hp) {
        if (p & GAME_A) { send_byte(0x16, 0); }
        ui.page = PLAY;
        *pressed = *held = 0;                /* a click here must not dig after respawning */
        for (int i = 0; i < n; ++i) if (keys[i] == 27 || keys[i] == 'q') return 1;
        return 0;
    }
    if (!vp.play) {
        for (int i = 0; i < n; i++) if (keys[i] == 27) return 1;
        return 0;
    }
    if (p & GAME_BAG) ui.page = ui.page == PACK ? PLAY : PACK;
    if (ui.page == PACK) pack_key(p | (p & SIDE_L ? GAME_LEFT : 0) | (p & SIDE_R ? GAME_RIGHT : 0));   /* A, D too */
    if (ui.page != TYPE && (p & (GAME_NEXT | GAME_PREV)))
        select_slot((ui.selected + (p & GAME_NEXT ? 1 : 8)) % 9);
    for (int i = 0; i < n; ++i) {
        char c = keys[i];
        if (c == 27) {
            if (!ui.page) return 1;
            ui.page = PLAY;
            ui.len = 0;
        } else if (ui.page == TYPE) {
            if (c == '\n' || c == '\r') {
                if (ui.len) {
                    ui.edit[ui.len] = 0;
                    begin(1);
                    put_string(ui.edit);
                    send();
                }
                ui.len = ui.page = 0;
            } else if (c == '\b') { if (ui.len) --ui.len; }
            else if (c >= ' ' && ui.len < sizeof ui.edit - 1) ui.edit[ui.len++] = c;
        } else {
            if (c >= 'A' && c <= 'Z') c |= 32;
            if (c == 'e') ui.page = ui.page == PACK ? PLAY : PACK;
            else if (ui.page == PACK && c == 'c') ui.cursor = ui.window ? (ui.kind == BOX ? 64 : 46) : 1;
            else if (ui.page == PACK && c == 'r') ui.cursor = 0;
            else if (ui.page == PACK && (c == '\n' || c == '\r')) click(0, 0);   /* as Space */
            else if (ui.page != PACK && c == 't') { ui.page = TYPE; ui.len = 0; }
            else if (c == 'q') return 1;
            else if (c >= '1' && c <= '9') {
                if (ui.page == PACK) click(c - '1', 2);
                else select_slot(c - '1');
            }
        }
        modal |= ui.page;
    }
    /* Closing a 1.8 crafting window drops its contents. Keep it open
     * until the carried stack and the ingredient slots are safely empty. */
    if (modal == PACK && ui.page != PACK) {
        unsigned busy = ui.pending || ui.slot[45].n;
        /* A furnace or a box keeps what is in it. */
        if (!ui.window || ui.kind == TABLE)
            for (int i = ui.window ? 46 : 1; i <= (ui.window ? 54 : 4); ++i) busy |= ui.slot[i].n;
        if (busy) {
            ui.page = PACK;
            ui.blocked = 1;
        } else {
            send_byte(0x0d, ui.window);
            if (ui.window) { ui.window = ui.slot[0].n = 0; ui.cursor = 9; }
        }
    }
    if (modal || ui.page) *pressed = *held = 0;
    return 0;
}

/* Gray on the text pages (docs/VOX.md, "Four shades on the LCD"): pump()
 * draws each of them again for every phase, so a shade is that phase's dots.
 * tone: the rows dark at level 1 and 2 this phase, by x & 7. */
static const uint8_t (*tone)[8];
__attribute__((noinline)) static void clear_page(void) { memset(rx, 0, sizeof rx); }

static unsigned dots(unsigned x, unsigned level) { return level > 2 ? 255u : level ? tone[level - 1][x & 7] : 0u; }

/* Rows ROWS of rx's columns x0..x1-1 at gray LEVEL: under what is drawn
 * (how 0), around it with the drawn turned white (1), or over it (2). */
static void shade(unsigned x0, unsigned x1, unsigned rows, unsigned level, unsigned how)
{
    for (unsigned x = x0; x < x1; ++x) {
        unsigned d = rows & dots(x, level), p = rx[x];
        rx[x] = (uint8_t)(how == 2 ? (p & ~rows) | d : how ? (p & ~rows) | (d & ~p) : p | d);
    }
}

__attribute__((noinline)) static void shade_page(unsigned rows, unsigned level, unsigned how)
{
    shade(0, 128, rows, level, how);
}

/* Small, position-independent labels. Unlisted items keep their numeric ID. */
static const char *label(const struct item *s, char fallback[6])
{
    static const uint8_t delta[] = { 1,1,1,1,1,1,6,1,1,1,1,1,1,2,15,15,4,4,3,24,77,98,3,1,1,1,14,15,1,1,22,1,44,27,1 };
    static const char names[] = "Stone\0Grass\0Dirt\0Cobble\0Planks\0Sapling\0Sand\0Gravel\0GoldOre\0IronOre\0CoalOre\0Log\0Leaves\0Glass\0Wool\0Torch\0Chest\0Table\0Furnace\0Fence\0Log\0Apple\0Coal\0Diamond\0Iron\0Gold\0Stick\0Seeds\0Wheat\0Bread\0Pork\0Cooked\0Steak\0Carrot\0Potato\0";
    if (!s->n) return "Empty";
    unsigned id = item_id(s);
    const char *name = names;
    for (unsigned i = 0, at = 0; i < sizeof delta; ++i) {
        at += delta[i];
        if (at == id) return name;
        while (*name++) {}
    }
    nn_snprintf(fallback, 6, "%u", id);
    return fallback;
}

/* Original miniature 5x7 silhouettes. The other eight pixels hold a
 * two-digit count. Unlisted stacks still show their name/ID on focus. */
static void item_ink(unsigned x, unsigned k)
{
    static const uint8_t shape[][5] = {
        {62,99,97,99,62}, {126,66,74,66,126}, {10,42,42,42,10},
        {127,65,93,65,127}, {119,85,93,85,119}, {28,62,59,62,28},
        {64,32,16,8,4}, {60,74,73,74,60}, {4,14,125,14,4},
        {6,2,127,2,6}, {127,73,127,73,127}, {62,107,121,107,62},
        {31,7,7,7,31}, {14,62,60,62,14}, {126,14,14,14,126}, {96,124,0,124,96}
    };
    /* Block/item ID in the upper 12 bits, index into shape in the low four. */
    static const uint16_t icons[] = {
        1<<4|1, 3<<4|2, 4<<4|4, 5<<4|4, 17<<4|3, 162<<4|3, 18<<4|5, 50<<4|8, 58<<4|10,
        260<<4|7, 263<<4|5, 270<<4|9, 274<<4|9, 280<<4|6, 297<<4|11
    };
    struct item *s = at(k);
    if (s->n) {
        unsigned id = item_id(s), icon = 0;
        for (unsigned i = 0; i < sizeof icons / sizeof icons[0]; i++)
            if ((icons[i] >> 4) == id) icon = icons[i] & 15;
        if (id >= 298 && id <= 317) icon = 12 + (id-298)%4;
        memcpy(rx+x, shape[icon], 5);
        char t[4];
        nn_snprintf(t, sizeof t, "%u", (unsigned)s->n);
        vox_text(x + (s->n < 10 ? 9 : 5), t);
    } else if (k >= 5 && k <= 8) {                      /* an empty armour slot: its outline in gray */
        for (unsigned j = 0; j < 5; ++j) rx[x + 4 + j] = (uint8_t)(shape[12 + k - 5][j] & dots(x + 4 + j, 2));
    }
}

/* A light gray tile; the one chosen black, what is on it white. */
static void tile(unsigned x, unsigned selected)
{
    shade(x, x + 13, 0x7f, selected ? 3 : 1, selected);
}

static void cell(unsigned x, unsigned k, unsigned focus)
{
    item_ink(x, k);
    tile(x, k == focus);
}

static void row(unsigned first, unsigned highlight)
{
    clear_page();
    for (unsigned i = 0; i < 9; ++i) cell(1 + 14*i, first+i, highlight);
}

/* The belt's ink, unlike its shading, is independent of the LCD phase. */
static void belt(void)
{
    if (!gray.belt_valid) {
        char id[6];
        nn_snprintf(big->hand, sizeof big->hand, hand()->n ? "%s %u" : "%s", label(hand(), id), (unsigned)hand()->n);
        memset(rx, 0, 128);
        for (unsigned i = 0; i < 9; ++i) item_ink(1 + 14*i, 36 + i);
        memcpy(big->belt, rx, 128);
        gray.belt_valid = 1;
    }
}

/* What is in hand (HAND) or under the cursor, and NOTE at x, white on dark
 * gray; or why the window cannot close yet. */
static void info(char *t, unsigned hand, const char *note, int x)
{
    struct item *s = hand ? ui.slot + 45 : at(ui.cursor);
    char id[6];
    nn_snprintf(t, 36, "%s %s x%u", hand ? "Hand" : "Slot", label(s, id), (unsigned)s->n);
    if (ui.blocked && hand) strcpy(t, ui.window && ui.kind != TABLE ? "Empty hand first" : "Empty hand and grid first");
    else vox_text(x, note);
    vox_text(2, t);
    shade_page(255, 2, 1);
}

/* A furnace's or a box's page i: a line on what is chosen, then its slots
 * and the player's pack and belt (a big chest's rows scroll). */
static void box_page(int i, char *t)
{
    unsigned k = ui.cursor, n = (ui.size + 8u) / 9u;
    if (!i) info(t, ui.slot[45].n, ui.kind == FURNACE ? "FURNACE" : "CHEST", ui.kind == FURNACE ? 98 : 106);
    else if (ui.kind == FURNACE) {
        if (i > 3) { row(i == 7 ? 36 : 9u * (i - 3), k); return; }
        if (i != 2) { cell(30, i == 1 ? 46 : 47, k); return; }
        /* The fire left under the input, the progress as an arrow to the result. */
        unsigned fire = ui.prop[1] ? ui.prop[0] * 13u / ui.prop[1] : 0, cook = ui.prop[2] * 28u / (ui.prop[3] ? ui.prop[3] : 200u);
        if (fire > 13) fire = 13;
        if (cook > 28) cook = 28;
        rx[78] = 0x7e; rx[79] = 0x3c; rx[80] = 0x18;
        shade(30, 30 + fire, 0x3c, 3, 2);
        shade(30 + fire, 43, 0x3c, 1, 2);
        shade(50, 50 + cook, 0x3c, 3, 2);
        shade(50 + cook, 78, 0x3c, 1, 2);
        cell(84, 48, k);
    } else {
        unsigned r = (k >= 64 ? k - 64 : 9 * n + k - 9) / 9;
        if (r < ui.top) ui.top = (uint8_t)r;
        if (r > ui.top + 6u) ui.top = (uint8_t)(r - 6);
        r = ui.top + (unsigned)i - 1;
        if (r >= n) { row(9 + 9 * (r - n), k); return; }
        for (unsigned c = 0; c < 9 && r * 9 + c < ui.size; ++c) cell(1 + 14 * c, 64 + r * 9 + c, k);
        if (r == n - 1) shade_page(0x80, 2, 2);      /* a line under the box's own rows */
    }
}

__attribute__((noinline)) static void cursor_cell(unsigned x, unsigned k)
{
    cell(x, k, ui.cursor);
}

static void pack_page(int i, char *t)
{
    static const uint8_t figure[2][12] = {
        {0,128,192,190,162,190,190,162,190,192,128,0},
        {0,15,1,127,127,15,15,127,127,1,15,0}
    };
    if (ui.window && ui.kind != TABLE) box_page(i, t);
    else if (ui.window && i < 3) {
        for (int j = 0; j < 3; j++) cursor_cell(14*j, 46 + 3*i + j);
        if (i == 1) { vox_text(46, "->"); cursor_cell(59, 0); }
        if (i == 0) vox_text(50, "3x3 CRAFT");
        if (i == 2) {
            char id[6];
            nn_snprintf(t, 36, "%s x%u", label(ui.slot+45, id), (unsigned)ui.slot[45].n);
            vox_text(55, ui.blocked ? "Empty grid + hand" : t);
        }
    } else if (i < 2) {
        cursor_cell(1, 5+2*i);
        cursor_cell(15, 6+2*i);
        memcpy(rx+34, figure[i], 12);
        cursor_cell(58, 1+2*i);
        cursor_cell(72, 2+2*i);
        if (!i) vox_text(91, "CRAFT");
        else {
            vox_text(92, "->");
            cursor_cell(108, 0);
        }
    } else if (i == 2 || i == 6) info(t, i == 2, i == 2 ? "3 split" : "5 move", 88);
    else row(i == 7 ? 36 : 9*(i-2), ui.cursor);
}

__attribute__((noinline)) static void panel(int i)
{
    char t[36];
    clear_page();
    if (!ui.hp) {
        if (i == 2) game_page_text(rx, -1, "You died", 1);
        if (i == 5) vox_text(-1, "5 / Space to respawn");
        shade_page(255, 1, 0);
    } else if (ui.page == TYPE) {
        if (!i) {
            vox_text(-1, "CHAT   Enter send   Esc back");
            shade_page(255, 2, 1);
        }
        if (i >= 2 && i <= 4) vox_text(1, ui.line[i-2]);
        if (i == 7) {
            ui.edit[ui.len] = 0;
            nn_snprintf(t, sizeof t, ">%s_", ui.edit + (ui.len > 29 ? ui.len - 29 : 0));
            vox_text(0, t);
            shade_page(255, 1, 0);
        }
    } else pack_page(i, t);
}

/* The view in four shades (docs/GRAYSCALE.md, sdk/include/nngray4.h):
 * screen pages 1-6 as 64 columns of two pixels, 2 bits a pixel (vr_page),
 * shown as three 1-bit pictures in turn, one each scan of the panel. pump()
 * writes the next picture when its time comes; play() calls it between the
 * renderer's columns, and receive() and pump_for() while waiting. Not from
 * inside the renderer: the LCD write's system call runs on vox's 1 KB stack,
 * and on top of the renderer's frame it overflowed (the board rebooted).
 * The text pages (HUD, belt, menus, the title screen) have gray too: pump()
 * shades them for each phase, reusing the belt ink and HUD labels.
 * The picture goes out in rx, which is free wherever pump() runs.
 * With LCDSCAN the timer writes the most recent complete plane
 * pairs, even while the game waits for Flash, and pump() writes only the
 * text pages with the timer's phase. Older firmware uses the path above. */

/* Held item or focused mob, FPS and mode. Health and food use /dev/seg. */
static void hud(void)
{
    belt();
    clear_page();
    vox_text(1, mob_target ? mob_spec[mob_target - 1u].label : big->hand);
    vox_text(104, big->fps);
    if (ui.mode == 1) vox_text(124, "C");
    shade_page(0x7f, 2, 1);                          /* white on dark gray */
    shade_page(0x80, 3, 2);                          /* a line under it */
}

/* Text page i for this phase, in rx. */
static void ui_page(int i)
{
    if (ui.page || !ui.hp) panel(i);
    else if (!i) hud();
    else if (i == 7) {
        memcpy(rx, big->belt, 128);  /* page zero refreshed the cache */
        for (unsigned k = 0; k < 9; ++k) tile(1 + 14*k, k == ui.selected);
    } else {                                            /* 5, 6: the newest chat, over the view */
        clear_page();
        if (i >= 5) vox_text(1, ui.line[i - 4]);
        shade_page(255, 1, 0);
    }
}

__attribute__((noinline)) void vox_refresh(void)
{
    /* A scene only publishes rendered pages after enabling its UI mask. */
    if (!gray.ui) return;
    /* Input and packets can change panels before play rebuilds their mask.
     * In that interval neither the previous page layout nor its view applies. */
    if ((gray.ui == 0xff) != (ui.page || !ui.hp)) return;
    if (scan_ok) {
        unsigned phase = scan.phase;
        if (phase >= NNGRAY4_PHASES || phase == ui_phase) return;
        ui_phase = (uint8_t)phase;
        tone = nngray4_phase_masks[phase];
        for (unsigned p = 0; p < 8; ++p) if (gray.ui >> p & 1) {
            ui_page((int)p);
            game_write_page((int)p, rx);
        }
        return;
    }
    uint32_t now = nngray4_micros();
    int32_t early = (int32_t)(gray.next - now);
    if (early > 1000) return;                          /* the last millisecond is waited for */
    if (early < -(int32_t)NNGRAY4_LATE_US) {
        gray.next = now;
        if (GRAY_PAGES) ++gray_late;
    }
    tone = nngray4_phase_masks[gray.phase];
    int next_page = -1;
    for (unsigned i = 0; i < 8; ++i) {
        if (gray.ui >> i & 1) ui_page((int)i);
        else if (GRAY_PAGES >> i & 1) {
            const uint8_t *l = view[i - 1][0], *h = view[i - 1][1];
            for (unsigned x = 0; x < 128; x += 2) {
                unsigned a = l[x >> 1], b = h[x >> 1], ab = a & b, k = x & 7;
                rx[x] = (uint8_t)(ab | (a & tone[0][k]) | (b & tone[1][k]));
                rx[x + 1] = (uint8_t)(ab | (a & tone[0][k + 1]) | (b & tone[1][k + 1]));
            }
            /* The crosshair, centred on (64,32): black over levels 0-1, white
             * over 2-3, the same in every phase, so it stays sharp on gray. */
#define CROSS(x, m) (rx[x] = (uint8_t)((rx[x] & ~(m)) | ((m) & ~h[(x) >> 1])))
            if (i == 3) CROSS(64, 0xc0);
            if (i == 4) for (unsigned x = 62; x <= 66; ++x) { unsigned m = x == 64 ? 7 : 1; CROSS(x, m); }
#undef CROSS
        } else continue;
        /* Page 0 a little before the phase, the others at it (nngray4_show). */
        /* After the first nonzero page, we are already past this deadline. */
        if (next_page <= 1) nngray4_until(i ? gray.next : gray.next - NNGRAY4_LEAD_US);
        /* /dev/lcd advances on success. A skip or short/error needs a seek. */
        next_page = game_write_page(next_page == (int)i ? -1 : (int)i, rx) == GAME_W ? (int)i + 1 : -1;
    }
    gray.next += NNGRAY4_US;
    gray.phase = gray.phase == NNGRAY4_PHASES - 1 ? 0 : gray.phase + 1;
}

/* Wait MS, reading the keys, the gray going on. */
static void pump_for(uint32_t ms)
{
    uint32_t end = sys_uptime() + ms;
    do {
        pump();
        game_poll();
        if (!(GRAY_PAGES | gray.ui)) sys_sleep(ms);
        else
        if (scan_ok) sys_sleep(1);
        else
        nngray4_until(gray.next - 1000);
    } while (
             (GRAY_PAGES | gray.ui) &&
             (int32_t)(end - sys_uptime()) > 0);
}

static void server_page(int i, const char *left, const char *right);
/* Draw a single static bar, not the temporal gray frame, while chunks arrive. */
static void screen(void)
{
    GRAY_PAGES = gray.ui = 0;
    for (int i = 0; i < 8; ++i)
        server_page(i, i == 2 ? "LOADING WORLD" : "", 0);
}

static void load_bar(unsigned done)
{
    char label[12];
    nn_snprintf(label, sizeof label, "%u / 49", done);
    server_page(3, label, 0);
    clear_page();
    for (unsigned x = 14; x < 114; ++x)
        rx[x] = x == 14 || x == 113 || x - 15 < done * 2u ? 0x3c : 0x24;
    game_write_page(4, rx);
}

/* Read for MS, extending a busy play slice to one tick. 0 on close. */
static int receive(uint32_t ms)
{
    uint32_t start = sys_uptime();
    struct nn_sockinfo i;
    do {
        if (sys_sockinfo(sock, &i)) return 0;
        if (!i.rx) return i.state == NN_SS_ESTABLISHED;
        if (i.rx >= 1024 && ms < 50) ms = 50;
        /* Inside a long field (terrain, mostly) no block change can come. */
        unsigned most = vp.need - vp.got >= sizeof rx ? sizeof rx : vs_room();
        int n = sys_read(sock, rx, i.rx < most ? i.rx : most);
        if (n <= 0) return 0;
        me.bytes += (uint32_t)n;
        vp_feed(&vp, rx, (uint32_t)n);
        vs_flush(&world, rx);
        vs_late(&world, rx);
        if (me.owe) answer();
        pump();
    } while (!me.end && sys_uptime() - start < ms);
    return 1;
}

/* Looking: the mouse turns and tilts; VR1 tilts when it is turned (its
 * middle is level, its ends straight up and down), so a knob left anywhere
 * does not hold the view. Mouse
 * buttons: left breaks, right places. Only a held left button repeats. */
static void look(unsigned *pressed, unsigned *held)
{
    int k = game_knob(), dx = game_mouse_dx(), dy = game_mouse_dy();
    unsigned b = game_mouse_buttons();
    if (*pressed & GAME_MOUSE_LEFT) *pressed |= DIG;
    if (*pressed & GAME_MOUSE_RIGHT) *pressed |= PLACE;
    me.yaw = (uint16_t)(me.yaw + dx * 96);
    me.pitch -= dy * 64;
    if (k >= 0 && (me.knob < 0 || k - me.knob > 48 || me.knob - k > 48)) {
        if (me.knob >= 0) me.pitch = (k - 2048) * 8;
        me.knob = (int16_t)k;
    }
    if (b & NN_MOUSE_LEFT) *held |= DIG;
    if (me.pitch > LOOK_MAX) me.pitch = LOOK_MAX;
    if (me.pitch < -LOOK_MAX) me.pitch = -LOOK_MAX;
}

static void update_atlas(void);

static void play(void)
{
    uint32_t last = sys_uptime(), idle = 0;
    unsigned tap = 0;
    uint32_t shown = last, last_chunk = last, last_pose = last, columns = 0;
    unsigned bar = ~0u, waiting = 1;
    for (;;) {
        unsigned pressed = game_pressed(), held = game_held();
        /* Pad 1 cancels a pending connection and uses an item in play.
         * Escape and q arrive separately in the typed character queue. */
        if (pressed & GAME_QUIT) pressed |= PLACE;
        if (controls(&pressed, &held)) break;
        /* Drain terrain while joining. During play reserve most of a tick
         * for input and rendering, allowing more for a full receive queue. */
        int loading = waiting || !me.ground;
        int got = receive(loading ? 400 : ui.asked ? 100 : 12);
        if (!got) { if (!me.end) me.end = "the server closed the connection"; }
        if (me.end) break;
        if (me.owe & OWE_FOLLOW) {                      /* teleported */
            me.owe = 0;
            follow(1);
        }
        if (ui.hp && (!me.ground || me.loading || waiting)) {
            uint32_t now = sys_uptime();
            if (columns != me.columns) { last_chunk = now; columns = me.columns; }
            if (me.ground && (!me.loading || view_ready())) {
                me.loading = waiting = 0;
                last = shown = now;
            } else {
                if (!waiting) { waiting = 1; bar = ~0u; last_chunk = now; screen(); }
                if (bar != me.count) { bar = me.count; load_bar(bar); }
                if (now - last_chunk >= 30000u) { me.end = "World load incomplete"; break; }
                /* A slow initial stream can put the server's Keep Alive
                 * behind several MiB of chunks in TCP. Report our unchanged
                 * pose in the meantime, just as when standing still in play. */
                if (me.placed && now - last_pose >= 1000) {
                    send_move();
                    last_pose = now;
                }
                last = now;
                game_mouse_dx(); game_mouse_dy();
                sys_sleep(5);
                game_poll();
                continue;
            }
        }
        if (me.ground) {
            uint32_t started = sys_uptime();
            vs_detail_pull(&world, rx);
            pump();
            if (sys_uptime() - started < 4) vs_detail_pull(&world, rx);
        }
        const unsigned move_keys = GAME_UP | GAME_DOWN | GAME_LEFT | GAME_RIGHT | SIDE_L | SIDE_R;
        tap = ui.page || !ui.hp ? 0 : tap | (pressed & move_keys);
        if ((pressed & GAME_QUIETER) && !ui.page) full_quality ^= 1;
        if (!ui.page && ui.hp) look(&pressed, &held);
        else { pressed = held = 0; game_mouse_dx(); game_mouse_dy(); }
        uint32_t now = sys_uptime();
        if (now - last > 1000) last = now - 50;          /* fell behind: skip, do not race */
        /* The server drops who is silent for 30 s, the dead too. */
        if (!ui.hp && me.placed && now - last_pose >= 1000) {
            send_move();
            last_pose = now;
        }
        for (; now - last >= 50; last += 50) {
            int32_t was[4] = { me.pos[0], me.pos[1], me.pos[2], me.yaw + me.pitch * 7 };
            if (!ui.hp) continue;
            /* A complete down/up pair can arrive between frames. Use its
             * edge for one tick, not for every catch-up tick. */
            tick(held | tap);
            tap = 0;
            if (!me.placed) continue;
            if (me.ground) follow(0);
            if (was[0] != me.pos[0] || was[1] != me.pos[1] || was[2] != me.pos[2] || was[3] != me.yaw + me.pitch * 7 ||
                ++idle >= 20) {
                idle = 0;
                send_move();
            }
            pump();
        }
        if (ui.dug && !me.ground) dig(1);
        int32_t eye[3] = { me.pos[0], me.pos[1] + EYE, me.pos[2] };
        mobs_frame(eye);
        use(pressed, held, now);
        vs_late(&world, rx);                            /* a block mined */
        vr_frame = (uint8_t)(now >> 9);                 /* the water moves two texels a second */
        /* The text pages: pump() draws them, each phase. A menu or the
         * death screen takes them all; playing, the top line and the belt,
         * and pages 5-6 while a chat line is new. */
        unsigned text = ui.page || !ui.hp ? 0xffu : (int32_t)(ui.notice - now) > 0 ? 0xe1u : 0x81u;
        vr_sample = !full_quality;
        if (text != 0xff && !scene_since) scene_since = now;
        gray.title = 0;
        if (text != gray.ui) ui_phase = 0xff;
        gray.ui = (uint8_t)text;
        GRAY_PAGES &= (uint8_t)~text;
        if (text == 0xff) { pump_for(30); continue; }
        vr_begin(&world, eye, me.yaw, me.pitch);
        for (int i = 1; i < 7; i++) {
            if (text >> i & 1) continue;
            /* A column at a time, the phases going out between: from here,
             * not from inside the renderer, so the LCD's system call does
             * not sit on the renderer's stack frame. */
            unsigned pair = scan_ok ? spare : (unsigned)i - 1u;
            vr_start(view[pair][0], view[pair][1], i);
            for (int x = 0; x < 64; ++x) { vr_column(x); pump(); }
            if (scan_ok) {
                unsigned old = scan.slot[i - 1];
                __asm__ volatile("" ::: "memory"); /* publish both planes together */
                scan.slot[i - 1] = spare;
                spare = (uint8_t)old;
            }
            game_poll();  /* retain quick press/release edges during a frame */
            GRAY_PAGES |= (uint8_t)(1u << i);
        }
        update_atlas();
        pump();
        game_poll();
        if (!(++me.frames & 7u)) {
            now = sys_uptime();
            unsigned fps = 80000u / (now - shown + 1);
            shown = now;
            nn_snprintf(big->fps, sizeof big->fps, "%u.%u", fps / 10, fps % 10);
        }
    }
    vs_save(&world, rx);                                /* the files as the window has them */
}

static int parse_ip(const char *s, uint8_t ip[4])
{
    for (int i = 0; i < 4; ++i) {
        unsigned v = 0, digits = 0;
        while ((unsigned)(*s - '0') <= 9 && digits < 3) {
            v = v * 10u + (unsigned)(*s++ - '0');
            ++digits;
        }
        if (!digits || v > 255 || *s != (i < 3 ? '.' : 0)) return -1;
        ip[i] = (uint8_t)v;
        ++s;
    }
    return 0;
}

static unsigned parse_port(const char *s)
{
    unsigned port = 0;
    for (unsigned i = 0; i < 5 && (unsigned)(*s - '0') <= 9; ++i)
        port = port * 10u + (unsigned)(*s++ - '0');
    return !*s && port <= 65535u ? port : 0;
}

static void server_page(int i, const char *left, const char *right)
{
    memset(rx, 0, sizeof rx);
    game_page_text(rx, right ? 4 : -1, left, !i);
    if (right) vox_text(36, right);
    if (!i)
        for (unsigned x = 0; x < GAME_W; ++x) rx[x] ^= 255;
    game_write_page(i, rx);
}

/* Split the first line of a server settings file in place. */
static int config(const char *path, char **word)
{
    char *buf = (char *)rx;
    int fd = sys_open(path, O_RDONLY), n = 0, len;
    if (fd < 0) return 0;
    len = sys_read(fd, buf, sizeof rx - 1);
    sys_close(fd);
    if (len < 0) return 0;
    buf[len] = 0;
    for (char *p = buf; *p && *p != '\r' && *p != '\n';) {
        if (*p == ' ' || *p == '\t') { ++p; continue; }
        if (n == 3) return 4;
        word[n++] = p;
        while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') ++p;
        if (!*p) break;
        if (*p == '\r' || *p == '\n') { *p = 0; break; }
        *p++ = 0;
    }
    return n;
}

static void format_ip(char *out, const struct nn_sockaddr *addr)
{
    nn_snprintf(out, 17, "%u.%u.%u.%u", addr->ip[0], addr->ip[1], addr->ip[2], addr->ip[3]);
}

static const char no_ram[] = "not enough RAM for the view";

static const char *connect(const struct nn_sockaddr *a)
{
    sock = sys_socket(NN_SOCK_TCP);
    if (sock < 0) return sock == SYS_ENOMEM ? no_ram : "No socket";
    if (!sys_connect(sock, a)) {
        struct nn_sockinfo i;
        uint32_t start = sys_uptime();
        do {
            if (sys_sockinfo(sock, &i) || i.state == NN_SS_CLOSED || i.state == NN_SS_CLOSE_WAIT) goto closed;
            if (i.state == NN_SS_ESTABLISHED) return 0;
            sys_sleep(20);
            char key;
            if ((game_pressed() & GAME_QUIT) || (game_typed(&key, 1) && (key == 27 || key == 'q')))
                return "Cancelled";
        } while (sys_uptime() - start < 5000);
        return "TCP timed out";
    }
closed:;
    struct nn_netcfg net;
    return !sys_netcfg(&net, NN_NET_GET) && !(net.link & 1) ? "No Ethernet link" : "Check server IP/port";
}

static const char atlas_path[] = "/usr/share/vox/terrain.vxt";

static int read_tile(int fd, unsigned slot, unsigned code, unsigned version)
{
    unsigned word = code < VR_ATLAS_SHAPES ? vr_material_word(code) :
                    vr_atlas_shape_word(code);
    int off = 4 + (int)(version == 2 ? word : word >> 4) * VR_ATLAS_BYTES;
    if (sys_lseek(fd, off, SEEK_SET) != off || sys_read(fd, rx, VR_ATLAS_BYTES) != VR_ATLAS_BYTES) return 0;
    vr_atlas_store(slot, code, rx);
    return 1;
}

static void read_atlas(void)
{
    vr_atlas_reset();
    int fd = sys_open(atlas_path, O_RDONLY);
    if (fd < 0) return;
    unsigned version = 0;
    if (sys_read(fd, rx, 4) == 4 && !memcmp(rx, "VXT", 3) && (rx[3] == '1' || rx[3] == '2'))
        version = rx[3] - '0';
    int size = version == 2 ? 65540 : 4100;
    int ok = version && sys_lseek(fd, 0, SEEK_END) == size;
    for (unsigned i = 0; i < VR_ATLAS_WARM && ok; ++i) ok = read_tile(fd, i, i + 1, version);
    if (!sys_close(fd) && ok) vr_atlas_ok = (uint8_t)version;
}

/* Read optional boxes once. The NXE loads defaults from .data. A
 * malformed, short or missing override must leave all defaults intact. */
static void read_models(void)
{
    int fd = sys_open("/usr/share/vox/models.vxm", O_RDONLY);
    if (fd < 0) return;
    int len = sys_read(fd, rx, VW_MODEL_BYTES + 5), closed = sys_close(fd);
    if (len != (int)(VW_MODEL_BYTES + 4) || closed || memcmp(rx, "VXM1", 4) ||
        !vw_models_validate(rx + 4)) return;
    memcpy(vw_models, rx + 4, VW_MODEL_BYTES);
}

/* Service a ray's request after drawing, never from the ray itself. */
__attribute__((noinline)) static void update_atlas(void)
{
    unsigned slot, code = vr_atlas_choose(&slot);
    if (!code || !vr_atlas_ok) return;
    int fd = sys_open(atlas_path, O_RDONLY);
    if (fd < 0) {
        /* The column spool may temporarily occupy the last descriptor or
         * heap space. Rays can request the tile again on the next frame. */
        if (fd != SYS_EMFILE && fd != SYS_ENOMEM) vr_atlas_ok = 0;
        return;
    }
    int ok = read_tile(fd, slot, code, vr_atlas_ok);
    if (sys_close(fd) || !ok) vr_atlas_ok = 0;
}

__attribute__((noinline)) static const char *dial(const struct nn_sockaddr *addr)
{
    server_page(3, "Connecting", 0);
    const char *error = connect(addr);
    if (!error) {
        vs_init();
        read_atlas();
        /* A chest can populate the workspace during the very first feed. */
        big = sys_alloc(sizeof *big);
        if (big) {
            strcpy(big->fps, "0.0");
            read_models();
            read_mob_catalog();
            return 0;
        }
        error = no_ram;
    }
    if (sock >= 0) { sys_close(sock); sock = -1; }
    return error;
}

/* Keep gameplay and reporting scratch off the cold editor-loader path. */
__attribute__((noinline))
static int finish_session(char *host, const char *name, const struct nn_sockaddr *addr, uint32_t began)
{
    ui.cursor = 9;
    ui.hp = ui.food = 20;
    /* stdin is unused. Keep both spare file descriptors free for columns. */
    int seg = sys_open("/dev/seg", O_WRONLY);
    if (seg >= 0) { ui.seg = sys_dup2(seg, 0) == 0; sys_close(seg); }
    me.owe |= OWE_SEG;
    me.knob = -1;
    me.step[1] = -1;                                    /* no block asked about yet */
    if (!me.end) {
        format_ip(host, addr);
        sys_lcdmode(NN_LCD_FAST);
        nngray4_divider(NNGRAY4_DIV);
        screen();
        scan.planes = (const uint8_t (*)[2][64])view;
        for (unsigned p = 0; p < 6; ++p) scan.slot[p] = (uint8_t)p;
        spare = 6;
        scan_ok = sys_lcdscan(&scan) == 0;
        /* Closed chests and each new render page initialize their own data
         * before a display phase can use the shared workspace. */
        vp_init(&vp, &sink);
        vp.mob_view = me.pos;
        begin(0x00);                                    /* Handshake: protocol 47, then login */
        put_varint(47);
        put_string(host);
        put_be(addr->port, 2);
        put(2);
        send();
        begin(0x00);                                    /* Login Start */
        put_string(name);
        send();
        play();
    }
    if (sock >= 0) sys_close(sock);
    if (ui.seg) sys_close(0);
    GRAY_PAGES = gray.ui = 0;
    if (scan_ok) sys_lcdscan(0);
    if (big) sys_free(big);
    nngray4_divider(NNGRAY4_KERNEL_DIV);
    sys_lcdmode(NN_LCD_NORMAL);
    if (me.end) { server_page(3, me.end, 0); sys_sleep(1500); }
    game_close();
    char *line = (char *)rx;
    int fd = sys_open("/home/vox.log", O_WRONLY | O_CREAT | O_APPEND);
    (void)began;
    int len = nn_snprintf(line, sizeof rx, "vox: %s; %u/49 chunks; %u frames; gray late %u\n",
                          me.end ? me.end : "ended", (unsigned)me.count, (unsigned)me.frames,
                          (unsigned)gray_late);
    printf("%s", line);
    if (fd >= 0) sys_write(fd, line, (size_t)len);
    if (fd >= 0) sys_close(fd);
    return me.end != 0;
}

int cmd_vox(int argc, char **argv)
{
    char *word[3] = { 0, "25565", "nnnix" }, host[17], name[VP_NAME_MAX + 1];
#ifdef NNNIX_HOST
    full_quality = 1;
    if (argc > 1 && !strcmp(argv[1], "-f")) { full_quality = 0; --argc; ++argv; }
#endif
    if (argc > 1 && !strcmp(argv[1], "-q")) { full_quality = 1; --argc; ++argv; }
    /* The address form is a program of its own: the two do not fit in APROM
     * together. It starts vox again with the address. Where it cannot take
     * over (vox was not launched, or it is not installed), use /etc/vox. */
    if (argc == 1) {
        char *form = "voxsetup";
        struct nn_exec req = { "/bin/voxsetup", &form, 1, -1, -1 };
        struct nn_stat st;
        if (!sys_stat(req.path, &st) && sys_launch(&req) >= 0) return 0;
    }
    int n = argc > 1 ? argc - 1 : config("/etc/vox", word);
    if (argc > 1)
        for (int i = 0; i < n && i < 3; ++i) word[i] = argv[i + 1];
    struct nn_sockaddr addr = { .port = (uint16_t)parse_port(word[1]) };
    int ip_ok = n && !parse_ip(word[0], addr.ip), name_ok = strlen(word[2]) <= VP_NAME_MAX;
    for (const char *p = word[2]; *p; ++p)
        if ((unsigned)((*p | 32) - 'a') > 25 && (unsigned)(*p - '0') > 9 && *p != '_')
            name_ok = 0;
    name_ok &= word[2][0] != 0;
    if (!ip_ok || !addr.port || !name_ok || n > 3) {
        printf("vox [-q] [IP [PORT [NAME]]]\n");
        return 2;
    }
    strcpy(name, word[2]);                              /* out of shared RX scratch */
    if (game_open("vox")) return 1;
    uint32_t began = sys_uptime();
    me.end = dial(&addr);
    return finish_session(host, name, &addr, began);
}
