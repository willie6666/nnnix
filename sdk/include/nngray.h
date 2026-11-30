/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Temporal-only four-shade bitplanes for the NUC140 1-bit LCD.
 * Display plane 0 for d% of each cycle and plane 1 for (100-d)%.
 * Level 0: both white; 1: dark in plane 0; 2: dark in plane 1; 3: both dark.
 * All pixels of one level share the same phase; no spatial dot patterns or
 * coordinate-dependent phase offsets. Physical brightness needs validation.
 */
#ifndef NNNIX_NNGRAY_H
#define NNNIX_NNGRAY_H
#include <stdint.h>
#define NNGRAY_FRAME 1024u
#define NNGRAY_PHASES 2u
#define NNGRAY_BYTES (NNGRAY_FRAME*NNGRAY_PHASES)

static inline void nngray_put(uint8_t *planes,int x,int y,unsigned level)
{
    if ((unsigned)x>=128 || (unsigned)y>=64) return;
    if (level>3) level=3;
    unsigned at=(unsigned)x+((unsigned)y>>3)*128u;
    uint8_t bit=(uint8_t)(1u<<((unsigned)y&7u));
    for (unsigned p=0;p<2;++p) {
        uint8_t *b=planes+p*NNGRAY_FRAME+at;
        if (level&(1u<<p)) *b|=bit;else *b&=(uint8_t)~bit;
    }
}

/* Tight page bounds of bytes that differ between the planes. Unchanging
 * white/black data needs one initial full-frame write, then can be skipped.
 * Eight fixed records: no allocation and no second output buffer. */
struct nngray_run { uint16_t offset,length; };
static inline unsigned nngray_runs(const uint8_t *planes,struct nngray_run runs[8])
{
    unsigned count=0;
    for (unsigned page=0;page<8;++page) {
        unsigned first=128,last=0;
        for (unsigned x=0;x<128;++x) {
            unsigned at=page*128+x;
            if (planes[at]!=planes[NNGRAY_FRAME+at]) {
                if (first==128) first=x;
                last=x;
            }
        }
        if (first!=128) runs[count++]=(struct nngray_run){(uint16_t)(page*128+first),(uint16_t)(last-first+1)};
    }
    return count;
}
#endif
