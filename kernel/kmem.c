/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "kmem.h"

#ifdef NNNIX_HOST
#define LOCK() 0u
#define UNLOCK(s) (void)(s)
#else
#include "../arch/nuc140/arch.h"
#define LOCK() irq_save()
#define UNLOCK(s) irq_restore(s)
#endif

#define MIN_SPLIT 16u
/* A used block's tag: "US" in the high half catches double frees and stray
 * pointers; the low half is the owning task's pid, or 0 for the kernel. */
#define USED_MAGIC 0x5553u
#define USED(owner) ((uint32_t)USED_MAGIC << 16 | (owner))
#define IS_USED(b) ((b)->tag >> 16 == USED_MAGIC)

struct block {
    uint32_t size;                   /* including the header */
    union { struct block *next; uint32_t tag; };
};
/* 8 bytes on the Cortex-M0; 16 on a 64-bit host where the tests run. */
#define HDR ((uint32_t)((sizeof(struct block) + 7u) & ~(size_t)7u))
_Static_assert(KMEM_HEADER == HDR, "KMEM_HEADER out of date");

static struct block *free_list;
static uint32_t total, free_now, lowest;     /* bytes free now, and the least since a reset */

#ifndef NNNIX_COMPACT
static struct kmem_profile profile;
#define SCAN_COUNT unsigned count = 0
#define SCANNED (++count)
static void profile_scan(unsigned n, struct block *b, unsigned need)
{
    if (n > profile.max_scan) profile.max_scan = n;
    if (!b) {
        if (need <= free_now) ++profile.fragmented;
        else ++profile.exhausted;
    }
}

void kmem_profile(struct kmem_profile *out)
{
    uint32_t s = LOCK();
    *out = profile;
    UNLOCK(s);
}
#define PROFILE(b, need) profile_scan(count, b, need)
#else
#define SCAN_COUNT ((void)0)
#define SCANNED ((void)0)
#define PROFILE(b, need) ((void)0)
#endif

/* Under the lock. */
__attribute__((noinline)) static void taken(uint32_t n) { free_now -= n; if (free_now < lowest) lowest = free_now; }
static char *heap_base, *heap_limit;

void kmem_init(void *start, void *end)
{
    uintptr_t a = ((uintptr_t)start + 7u) & ~(uintptr_t)7u;
    uintptr_t b = (uintptr_t)end & ~(uintptr_t)7u;
    free_list = 0;
    total = free_now = lowest = 0;
#ifndef NNNIX_COMPACT
    profile = (struct kmem_profile){ 0 };
#endif
    heap_base = heap_limit = (char *)a;
    if (b <= a + HDR + MIN_SPLIT) return;
    heap_limit = (char *)b;
    free_list = (struct block *)a;
    free_list->size = (uint32_t)(b - a);
    free_list->next = 0;
    total = free_list->size;
    free_now = lowest = total;
}

void *kmalloc(size_t size)
{
    if (!size || total < HDR || size > total - HDR) return 0;
    uint32_t need = (uint32_t)((size + 7u) & ~(size_t)7u) + HDR;
    uint32_t s = LOCK();
    struct block **link = &free_list, *b;
    SCAN_COUNT;
    while ((b = *link)) {
        SCANNED;
        if (b->size >= need) break;
        link = &b->next;
    }
    PROFILE(b, need);
    if (b) {
        if (b->size - need >= MIN_SPLIT + HDR) {
            struct block *rest = (struct block *)((char *)b + need);
            rest->size = b->size - need;
            rest->next = b->next;
            *link = rest;
            b->size = need;
        } else {
            *link = b->next;
        }
        b->tag = USED(0);
        taken(b->size);
    }
    UNLOCK(s);
    return b ? (char *)b + HDR : 0;
}

void *kmalloc_high(size_t size)
{
    if (!size || total < HDR || size > total - HDR) return 0;
    uint32_t need = (uint32_t)((size + 7u) & ~(size_t)7u) + HDR;
    uint32_t s = LOCK();
    struct block **link = &free_list, **best = 0, *b;
    SCAN_COUNT;
    for (; (b = *link); link = &b->next) {          /* address order: keep the last fit */
        SCANNED;
        if (b->size >= need) best = link;
    }
    b = best ? *best : 0;
    PROFILE(b, need);
    if (b) {
        if (b->size - need >= MIN_SPLIT + HDR) {
            b->size -= need;                            /* the free part stays where it is */
            b = (struct block *)((char *)b + b->size);
            b->size = need;
        } else {
            *best = b->next;
        }
        b->tag = USED(0);
        taken(b->size);
    }
    UNLOCK(s);
    return b ? (char *)b + HDR : 0;
}

/* Make p's block hold `size` bytes without moving it: by taking in the free
 * block right after it, when there is one large enough. 0 on success, -1 if
 * the caller must allocate anew and copy (an editor's buffer growing by a
 * little would otherwise need both copies at once). */
/* Caller holds LOCK and supplies a live block. */
static int grow_block(struct block *b, size_t size)
{
    if (size > total - HDR) return -1;
    uint32_t need = (uint32_t)((size + 7u) & ~(size_t)7u) + HDR;
    int ok = need <= b->size;
    uint32_t was = b->size;
    if (!ok) {
        struct block **link = &free_list, *next;
        while ((next = *link) && (char *)next < (char *)b + b->size) link = &next->next;
        if (next && (char *)next == (char *)b + b->size && b->size + next->size >= need) {
            uint32_t all = b->size + next->size;
            if (all - need >= MIN_SPLIT + HDR) {
                struct block *rest = (struct block *)((char *)b + need);
                struct block *after = next->next;    /* read before rest may overwrite next */
                rest->size = all - need;
                rest->next = after;
                *link = rest;
                b->size = need;
            } else {
                *link = next->next;
                b->size = all;
            }
            ok = 1;
            taken(b->size - was);
        }
    }
    return ok ? 0 : -1;
}

int kmem_grow(void *p, size_t size)
{
    if (!p) return -1;
    struct block *b = (struct block *)((char *)p - HDR);
    uint32_t s = LOCK();
    int e = IS_USED(b) ? grow_block(b, size) : -1;
    UNLOCK(s);
    return e;
}

static void free_block(struct block *b)
{
    free_now += b->size;
    struct block **link = &free_list, *next;
    while ((next = *link) && next < b) link = &next->next;
    b->next = next;
    *link = b;
    if (next && (char *)b + b->size == (char *)next) {      /* merge with the following block */
        b->size += next->size;
        b->next = next->next;
    }
    if (link != &free_list) {                                /* merge with the preceding block */
        struct block *prev = (struct block *)((char *)link - offsetof(struct block, next));
        if ((char *)prev + prev->size == (char *)b) {
            prev->size += b->size;
            prev->next = b->next;
        }
    }
}

void kfree(void *p)
{
    if (!p) return;
    struct block *b = (struct block *)((char *)p - HDR);
    uint32_t s = LOCK();
    if (IS_USED(b)) free_block(b);
    UNLOCK(s);
}

/* Public calls cannot assume p came from this allocator. Find an exact
 * allocated payload boundary using existing heap metadata under LOCK. */
static struct block *user_block(void *p, int (*allowed)(uint16_t))
{
    uintptr_t target = (uintptr_t)p;
    if (target < (uintptr_t)heap_base + HDR || target >= (uintptr_t)heap_limit || (target & 7u)) return 0;
    struct block *f = free_list;
    for (char *at = heap_base; (uintptr_t)at + HDR <= target; ) {
        struct block *b = (struct block *)at;
        if (b == f) f = f->next;
        else if ((uintptr_t)at + HDR == target && IS_USED(b) && allowed((uint16_t)b->tag)) return b;
        if (b->size < HDR || b->size > (size_t)(heap_limit - at)) break;
        at += b->size;
    }
    return 0;
}

int kmem_user_free(void *p, int (*allowed)(uint16_t))
{
    if (!p) return 0;
    uint32_t s = LOCK();
    struct block *b = user_block(p, allowed);
    if (b) free_block(b);
    UNLOCK(s);
    return b ? 0 : -1;
}

int kmem_user_grow(void *p, size_t size, int (*allowed)(uint16_t))
{
    uint32_t s = LOCK();
    struct block *b = user_block(p, allowed);
    int e = b ? grow_block(b, size) : -1;
    UNLOCK(s);
    return e;
}

void kmem_set_owner(void *p, uint16_t owner)
{
    struct block *b = (struct block *)((char *)p - HDR);
    uint32_t s = LOCK();
    if (IS_USED(b)) b->tag = USED(owner);
    UNLOCK(s);
}

/* The blocks tile the heap, so walk them by size; free blocks are recognised
 * by the (address-ordered) free list rather than by their contents. */
static void *find_owned(uint16_t owner)
{
    struct block *f = free_list;
    for (char *p = heap_base; p < heap_limit; p += ((struct block *)p)->size) {
        struct block *b = (struct block *)p;
        if (b == f) { f = f->next; continue; }
        if (b->tag == USED(owner)) return p + HDR;
    }
    return 0;
}

int kmem_reown(uint16_t from, uint16_t to)
{
    int n = 0;
    uint32_t s = LOCK();
    struct block *f = free_list;
    for (char *p = heap_base; p < heap_limit; p += ((struct block *)p)->size) {
        struct block *b = (struct block *)p;
        if (b == f) { f = f->next; continue; }
        if (b->tag == USED(from)) { b->tag = USED(to); ++n; }
    }
    UNLOCK(s);
    return n;
}

int kmem_free_owned(uint16_t owner)
{
    int n = 0;
    if (!owner) return 0;
    for (;;) {
        uint32_t s = LOCK();
        void *p = find_owned(owner);
        if (p) free_block((struct block *)((char *)p - HDR));
        UNLOCK(s);
        if (!p) return n;
        ++n;
    }
}

void kmem_stats(struct kmem_stats *out)
{
    uint32_t s = LOCK();
    out->total = total;
    out->free = out->largest = out->free_blocks = 0;
    for (struct block *b = free_list; b; b = b->next) {
        out->free += b->size;
        if (b->size > out->largest) out->largest = b->size;
        out->free_blocks++;
    }
    out->lowest = lowest;
    UNLOCK(s);
}

void kmem_reset_lowest(void)
{
    uint32_t s = LOCK();
    lowest = free_now;
    UNLOCK(s);
}

/* For crash reports: the header words of the block holding p and of the
 * block before it (out[0..1] that one's address and size, out[2] its tag
 * or free-list link, out[3..4] p's block size and tag). 0 if not found. */
int kmem_neighbours(const void *p, uint32_t out[5])
{
    char *prev = 0;
    for (char *b = heap_base; b < heap_limit;) {
        const struct block *h = (const struct block *)(void *)b;
        if (h->size < HDR || b + h->size > heap_limit) return 0;   /* a broken header */
        if ((const char *)p >= b && (const char *)p < b + h->size) {
            const struct block *q = (const struct block *)(void *)prev;
            out[0] = (uint32_t)(uintptr_t)prev;
            out[1] = q ? q->size : 0;
            out[2] = q ? q->tag : 0;
            out[3] = h->size;
            out[4] = h->tag;
            return 1;
        }
        prev = b;
        b += h->size;
    }
    return 0;
}
