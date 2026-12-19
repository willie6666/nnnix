/* SPDX-License-Identifier: GPL-3.0-or-later */
/* NXE loader (lib/nnlib.h). Runs in the calling task. The text runs from an
 * APROM slot (kernel/xip.c): one already holding it, or one written now, its
 * relocations applied on the way; only when APROM has no room does it come to
 * RAM. Data and bss always get RAM, the data read straight into the block.
 * Source text and relocations are checked against text_crc on every load.
 * A cached slot is also checked against the CRC taken when it was written.
 * Header and writable data are covered by data_crc. */
#include <stddef.h>
#include "exec.h"
#include "kmem.h"
#include "task.h"
#include "xip.h"
#include "../fs/vfs.h"
#include "../arch/nuc140/arch.h"
#include "../lib/string.h"

#define TEXT_MAX      (64u * 1024u)
#define DATA_MAX      (8u * 1024u)   /* data + bss */
#define DEFAULT_STACK 1024u
#define CHUNK         16u            /* words read at a time */
#if defined(NNNIX_HOST) || (defined(NNNIX_COMPACT) && !defined(NNNIX_COMPACT_DIAG))
#define EXEC_NATIVE 1
#else
#define EXEC_NATIVE 0
#endif
#define CACHE_DIFFERENT 2             /* warm native code differs from its source */
#define APROM_FAILED  1              /* load_text: APROM refused a word */

uint32_t lfs_crc(uint32_t crc, const void *buffer, size_t size);   /* fs/lfs_port.c, zlib's CRC-32 */

static int read_all(int fd, void *buf, uint32_t n)
{
    for (uint8_t *p = buf; n;) {
        int got = vfs_read(fd, p, n);
        if (got < 0) return got;
        if (!got) return SYS_ENOEXEC;                /* the file ends early */
        p += got;
        n -= (uint32_t)got;
    }
    return 0;
}

/* The file, read at given offsets: seeks only when the place changes. */
struct file_at { int fd; uint32_t pos; };

static int read_at(struct file_at *f, uint32_t pos, void *buf, uint32_t n)
{
    if (pos != f->pos) {
        int r = vfs_lseek(f->fd, (int32_t)pos, SEEK_SET);
        if (r < 0) return r;
    }
    f->pos = ~0u;
    int e = read_all(f->fd, buf, n);
    if (!e) f->pos = pos + n;
    return e;
}

static int header_ok(const struct nxe_header *h, uint32_t magic)
{
    return h->magic == magic && (magic == NXE_MAGIC || !(h->data | h->bss | h->stack)) && h->version == NXE_VERSION && h->lib_version <= NN_LIB_VERSION &&
           h->text && !(h->text % 4) && h->text <= TEXT_MAX && !(h->data % 4) && !(h->bss % 4) &&
           h->data <= DATA_MAX && h->bss <= DATA_MAX - h->data && h->entry < h->text && (h->entry & 1u) &&
           h->text_relocs <= h->text / 4u && h->data_relocs <= h->data / 4u &&
           (!h->stack || (h->stack >= 512u && h->stack <= 4096u));
}

/* Text relocations, read one at a time from where they are in the file:
 * with -fropi there are few (pointer tables), and this runs on the caller's
 * stack, under the APROM writes. */
struct relocs { uint32_t pos, left, next, crc; };

/* The next offset (they ascend), or ~0u after the last or when reading it
 * failed (the error in *e). */
static uint32_t next_reloc(struct file_at *f, struct relocs *r, int *e)
{
    if (r->next == ~0u && r->left) {
        if ((*e = read_at(f, r->pos, &r->next, 4u))) return r->next = ~0u;
        if (r->next == ~0u) { *e = SYS_ENOEXEC; return ~0u; }  /* internal sentinel, never an offset */
        r->crc = lfs_crc(r->crc, &r->next, 4u);
        r->pos += 4u;
        r->left--;
    }
    return r->next;
}

/* The text, relocated for `at`, into APROM (ram == 0, at: the slot's text) or
 * into RAM at ram. With both destinations zero, only preflight.
 * Checks it and its relocations against text_crc. */
__attribute__((noinline)) static int load_text(struct file_at *f, const struct nxe_header *h, uint32_t at, uint8_t *ram, int verify)
{
    const uint32_t text_pos = sizeof *h, rel_pos = text_pos + h->text;
    struct relocs r = { .pos = rel_pos, .left = h->text_relocs, .next = ~0u };
    uint32_t words[CHUNK], crc = ~0u, last = 0;
    int e = 0, different = 0;
    for (uint32_t done = 0; done < h->text;) {
        uint32_t n = h->text - done < sizeof words ? h->text - done : sizeof words;
        if ((e = read_at(f, text_pos + done, words, n))) return e;
        crc = lfs_crc(crc, words, n);
        for (uint32_t off; (off = next_reloc(f, &r, &e)) < done + n;) {
            if (off % 4u || off < last || off < done) return SYS_ENOEXEC;   /* unsorted or doubled */
            words[(off - done) / 4u] += at;
            last = off + 4u;
            r.next = ~0u;
        }
        if (e) return e;
        if (EXEC_NATIVE && verify) different |= !xip_matches(at + done, words, n);
        else if (ram) memcpy(ram + done, words, n);
        else if (at && xip_write(at + done, words, n / 4u)) return APROM_FAILED;
        done += n;
    }
    if (r.left || r.next != ~0u) return SYS_ENOEXEC;       /* a relocation past the end */
    /* CRC is linear: advance the raw text CRC with zero bytes, then
     * XOR the relocation CRC (seed zero) accumulated from the exact
     * entries we applied. Do not read relocation bytes a second time. */
    if (h->text_relocs) {
        memset(words, 0, sizeof words);
        for (uint32_t left = h->text_relocs; left;) {
            uint32_t k = left < CHUNK ? left : CHUNK;
            crc = lfs_crc(crc, words, 4u * k);
            left -= k;
        }
        crc ^= r.crc;
    }
    return ~crc == h->text_crc ? (different ? CACHE_DIFFERENT : 0) : SYS_ENOEXEC;           /* damaged or truncated upload */
}

/* Data into sb, relocated, checked with the header against data_crc. Not inlined: its buffer
 * would sit in exec_program's frame under load_text's. */
__attribute__((noinline)) static int load_data(struct file_at *f, const struct nxe_header *h, const uint8_t *text, uint8_t *sb)
{
    uint32_t pos = sizeof *h + h->text + 4u * h->text_relocs, rel[CHUNK];
    uint32_t crc = lfs_crc(~0u, h, offsetof(struct nxe_header, data_crc));
    int e = read_at(f, pos, sb, h->data);
    if (e) return e;
    crc = lfs_crc(crc, sb, h->data);
    pos += h->data;
    uint32_t next = 0;
    for (uint32_t done = 0; done < h->data_relocs;) {
        uint32_t k = h->data_relocs - done < CHUNK ? h->data_relocs - done : CHUNK;
        if ((e = read_at(f, pos + 4u * done, rel, 4u * k))) return e;
        crc = lfs_crc(crc, rel, 4u * k);
        for (uint32_t i = 0; i < k; ++i) {
            uint32_t off = rel[i] & ~3u;
            if (rel[i] & 2u || off < next || off > h->data - 4u) return SYS_ENOEXEC;
            next = off + 4u;
            if (text) *(uint32_t *)(void *)(sb + off) += (uint32_t)(uintptr_t)((rel[i] & NXE_RELOC_DATA) ? sb : text);
        }
        done += k;
    }
    return ~crc == h->data_crc ? 0 : SYS_ENOEXEC;
}

/* The text in APROM: a slot that has it, or one written now; 0 when there is
 * no room (or writing failed). Under the xip lock. */
static const uint8_t *text_in_aprom(struct file_at *f, const struct nxe_header *h, uint8_t *sb, int shell, int *e)
{
    uint32_t slot = 0, kind = UINT32_MAX;
    if (EXEC_NATIVE && shell) {
        slot = xip_shell_slot(h->text);
        if (!slot) { *e = SYS_ENOEXEC; return 0; }
    }
    if (EXEC_NATIVE && h->magic != NXE_MAGIC) {
        kind = h->magic;
        slot = kind == NXE_MENUUI_MAGIC ? xip_menu_slot(h->text) : xip_service_slot(h->text, kind == NXE_TELNET_MAGIC);
        if (!slot) { *e = SYS_ENOEXEC; return 0; }
    }
    const uint8_t *text = xip_find_at(h->text_crc, h->text, slot, kind);
    if (text) {
        /* A verified cached copy does not certify the current source. */
        int native = kind != UINT32_MAX;
        *e = load_text(f, h, native ? slot + XIP_HEADER : 0, 0, native);
        if (*e != CACHE_DIFFERENT) return *e ? 0 : text;
        /* A different same-key image never becomes a kernel callback. */
    }
    /* Validate the complete cold image before xip_begin evicts anything.
     * Recheck the actual bytes streamed into flash afterward; never trust
     * the preflight alone if the backing file changes between passes. */
    *e = load_data(f, h, 0, sb);
    if (!*e) *e = load_text(f, h, 0, 0, 0);
    if (*e) return 0;
    uint32_t at = xip_begin_at(h->text, slot);
    if (!at) return 0;
    *e = load_text(f, h, at, 0, 0);
    if (*e == APROM_FAILED) *e = 0;                         /* RAM will do */
    else if (!*e && !xip_commit_as(at, h->text, h->text_crc, kind)) return (const uint8_t *)(uintptr_t)at;
    return 0;
}

int exec_is_program_code(uint32_t pc)
{
    return (pc >= xip_base() && pc < 0x20000u && (!EXEC_NATIVE || !xip_kernel_code(pc))) || (pc >= 0x20000000u && pc < 0x20004000u);
}

static int load_image(const char *path, struct exec_image *out, uint32_t magic, int shell)
{
    struct file_at f = { vfs_open(path, O_RDONLY), 0 };
    if (f.fd < 0) return f.fd;
    struct nxe_header h;
    int e = read_at(&f, 0, &h, sizeof h);
    if (!e && !header_ok(&h, magic)) e = SYS_ENOEXEC;
    /* Require an exact envelope before allocating or opening a cache slot. */
    if (!e && vfs_lseek(f.fd, 0, SEEK_END) != (int)(sizeof h + h.text + 4u * h.text_relocs + h.data + 4u * h.data_relocs))
        e = SYS_ENOEXEC;
    f.pos = ~0u;
    if (e) { vfs_close(f.fd); return e; }
    uint32_t ram = h.data + h.bss, bytes = sizeof(struct loaded_image) + ram;
    /* Waiting loaders must not reserve RAM needed by the active loader's
     * fallback. Still reserve data/BSS before APROM might be changed. */
    xip_lock();
    struct loaded_image *block = kmalloc(bytes);
    if (!block) {
        xip_unlock();
        vfs_close(f.fd);
        return SYS_ENOMEM;
    }
    const uint8_t *text = text_in_aprom(&f, &h, (uint8_t *)(block + 1), shell, &e);
    if (EXEC_NATIVE && !e && !text && magic != NXE_MAGIC)
        e = xip_blocked() ? EXEC_XIP_BUSY : SYS_ENOMEM; /* never run a native callback from RAM */
    if (!e && !text && kmem_grow(block, bytes + h.text)) {
        /* Preserve the RAM fallback even if the first allocation sat before
         * an occupied block. Free it before requesting a larger one. */
        kfree(block);
        block = kmalloc(bytes + h.text);
        if (!block) e = xip_blocked() ? EXEC_XIP_BUSY : SYS_ENOMEM;
    }
    uint8_t *sb = block ? (uint8_t *)(block + 1) : 0;                   /* 8-byte aligned, like the block */
    if (!e) {
        *block = (struct loaded_image){ .slot = text ? (uint32_t)(uintptr_t)text - XIP_HEADER : 0,
                                        .kernel_text = EXEC_NATIVE && magic != NXE_MAGIC ? h.text : 0 };
        if (!text) {
            text = sb + ram;
            e = load_text(&f, &h, (uint32_t)(uintptr_t)text, sb + ram, 0);
        }
    }
    if (!e) e = load_data(&f, &h, text, sb);
    if (!e) xip_register(block);                           /* its slot is kept from now on */
    xip_unlock();
    vfs_close(f.fd);
    if (e) { kfree(block); return e; }
    memset(sb + h.data, 0, h.bss);
    *out = (struct exec_image){ block, (int (*)(int, char **))(void *)(text + h.entry),
                                h.stack ? h.stack : DEFAULT_STACK };
    return 0;
}

int exec_load(const char *path, struct exec_image *out) { return load_image(path, out, NXE_MAGIC, 0); }
#if EXEC_NATIVE
int exec_load_telnet(const char *path, struct exec_image *out) { return load_image(path, out, NXE_TELNET_MAGIC, 0); }

int exec_load_menu(const char *path, struct exec_image *out) { return load_image(path, out, NXE_MENUUI_MAGIC, 0); }

int exec_load_http(const char *path, struct exec_image *out) { return load_image(path, out, NXE_HTTPD2_MAGIC, 0); }
#endif

int exec_start(struct exec_image *image, const struct nn_exec *req, struct task **paused)
{
    struct loaded_image *block = image->block;
    int pid = SYS_EINVAL;
    if (req) {
        struct nn_spawn sp = { image->entry, req->argv, req->argc, req->fd_in, req->fd_out, image->stack };
        pid = spawn_child(&sp, block, paused);
    }
    if (pid < 0) xip_release(block);
    image->block = 0;
    return pid;
}

int exec_prepare(const struct nn_exec *req, struct task **paused)
{
    if (!req || !req->path || !req->argv || req->argc < 1 || req->argc > 12) return SYS_EINVAL;
    struct exec_image image;
    int e = exec_load(req->path, &image);
    if (e) return e == EXEC_XIP_BUSY ? SYS_ENOMEM : e;  /* keep sys_exec ABI */
    return exec_start(&image, req, paused);
}

int exec_program(const struct nn_exec *req) { return exec_prepare(req, 0); }


int exec_shell(int boot, int *status)
{
    struct task *self = task_self();
    if (self->user || self->image) return SYS_EINVAL;
    struct exec_image image;
    int e = load_image("/bin/nsh", &image, NXE_MAGIC, EXEC_NATIVE);
    if (e) return e;
    if (image.stack > self->stack_size) { xip_release(image.block); return SYS_ENOMEM; }
    /* Do not release on return: children can still share the image until
     * task_exit hangs them up and task_free drops the final reference. */
    image.block->refs = 1;
    self->image = image.block;
    char *args[] = { "nsh", boot ? "--boot" : 0, 0 };
    e = arch_call_sb((int (*)(int, char **, const void *))(void *)image.entry,
                     boot ? 2 : 1, args, image.block + 1);
    if (status) *status = e;
    return 0;
}
