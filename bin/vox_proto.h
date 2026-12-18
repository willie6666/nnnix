/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The Minecraft Java Edition protocol 47 (1.8.x) reader for vox, the board's
 * client (docs/MINECRAFT_PLAN.md). It takes the server's bytes in pieces of
 * any size and keeps no packet in RAM: packets of 125 KB (Map Chunk Bulk) go
 * by in under 400 bytes of state. Fields it does not need are skipped by the
 * packet's length, and so are the light arrays and biomes of chunks.
 *
 * The server must not compress (network-compression-threshold=-1) or encrypt
 * (online-mode=false); a request for either ends the stream with VP_FATAL.
 * tools/mcprobe.py is the reference: tests/host/test_vox_proto.c prints the
 * same event lines from the same captures. */
#ifndef VOX_PROTO_H
#define VOX_PROTO_H
#include <stdint.h>

#define VP_BULK_MAX 10               /* 0x26 column headers kept (Paper and vanilla send up to 10); more: VP_BULK_SKIPPED */
#define VP_NAME_MAX 16

enum {
    VP_UI = 0,         /* v[0] packet ID, v[1] byte count, text is binary during callback */
    VP_LOGIN = 1,      /* text: the name                                       */
    VP_JOIN,           /* v[0] entity id, v[1] game mode, v[2] dimension       */
    VP_RESPAWN,        /* v[0] dimension, v[1] game mode                       */
    VP_KEEPALIVE,      /* v[0] the id to send back                             */
    VP_POSITION,       /* v[0..2] x y z in 1/256 block (floor), v[3] yaw, v[4] pitch in
                          1/65536 turn (floor; yaw modulo a turn, pitch signed),
                          v[5] flags: bits 0-4 make x y z yaw pitch relative  */
    VP_COLUMN,         /* v[0] cx, v[1] cz, v[2] section mask, v[3] ground-up:
                          the blocks of its sections follow (vp_blocks)        */
    VP_READY,          /* cx, cz after all blocks of a full column arrived     */
    VP_UNLOAD,         /* v[0] cx, v[1] cz                                      */
    VP_BULK_SKIPPED,   /* v[0] columns in a 0x26 too large to follow           */
    VP_BLOCK,          /* v[0..2] x y z, v[3] id << 4 | meta                   */
    VP_CHAT,           /* v[0] JSON length, v[1] prefix bytes in text           */
    VP_KICK,           /* v[0] bytes of JSON (not kept)                        */
    VP_BAD,            /* v[0] packet id: shorter than its fields, or a chunk of
                          the wrong size; the rest of it was skipped          */
    VP_ITEM,           /* slot, item id (0 empty), count, damage                */
    VP_FATAL,          /* v[0] 1 encryption, 2 compression, 3 a broken length;
                          nothing more is read                                */
};

struct vp_event {
    uint8_t type;
    int32_t v[6];
    const char *text;                 /* valid during the callback */
};

/* Called for each event, and with the blocks of each section as they arrive:
 * COUNT block words, little-endian in LE (2 bytes each, id << 4 | meta), the
 * first at INDEX (y * 256 + z * 16 + x) of section SY of column CX, CZ. */
struct vp_sink {
    void (*event)(void *ctx, const struct vp_event *e);
    void (*blocks)(void *ctx, int32_t cx, int32_t cz, unsigned sy, unsigned index,
                   const uint8_t *le, unsigned count);
    void *ctx;
};

#ifdef VOX_MOB
#define VP_MOB_MAX 4
struct vp_mob {
    uint32_t key;                   /* non-negative wire entity ID + 1; 0 is empty */
    int32_t pos[3];                 /* signed wire coordinates in 1/32 blocks */
    uint8_t type;                   /* Java 1.8 Spawn Mob type */
};
#endif

struct vp {
    const struct vp_sink *sink;
    uint32_t left;                   /* bytes of the packet still to come */
    uint32_t need;                   /* of the current read */
    uint32_t v;                      /* a VarInt so far */
    uint32_t count;                  /* records still to read (0x22, 0x26) */
    int32_t pid;
    int32_t cx, cz;
    uint16_t mask, got;
    uint8_t in_packet, play, sky, read, step, shift, done, fatal;
    uint8_t ground, colsky, sy, bulk_n, bulk_i, odd, odd_byte;
    /* Bulk headers are contiguous and no RD_FIELD occurs while their
     * blocks go by. Keep the wire representation in the field buffer. */
#ifdef VOX_MOB
    const int32_t *mob_view;        /* optional live position (three Q12 coordinates) */
    struct vp_mob mob[VP_MOB_MAX];
#endif
    uint8_t field[320];              /* chat prefix or inventory scratch */
};

void vp_init(struct vp *p, const struct vp_sink *sink);
void vp_feed(struct vp *p, const uint8_t *bytes, uint32_t n);

/* The wire's numbers as the reader converts them, exposed for the client's
 * own packets and for tests: a big-endian double to 1/256 units (floor,
 * clamped to int32), a big-endian float in degrees to 1/65536 turn (floor,
 * modulo a turn). */
int32_t vp_f64_fix8(const uint8_t be[8]);
uint16_t vp_f32_angle(const uint8_t be[4]);
#endif
