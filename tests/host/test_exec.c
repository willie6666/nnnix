/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../../kernel/exec.c"
#include "check.h"

static struct {
    struct nxe_header h;
    uint32_t text;
} fixture;
static union {
    struct loaded_image align;
    uint8_t buf[128];
} heap;
static unsigned offset, allocated, locked, closed, probes, fail_alloc, spawns, fail_spawn, fail_fallback, blocked, begins, text_reads, cold_aprom;

static unsigned relocation_case, relocation_reads;
static uint32_t relocation_text[] = {0x12345678, 0xdeadbeef};

uint32_t lfs_crc(uint32_t crc, const void *buf, size_t n)
{
    const uint8_t *p = buf;
    while (n--) {
        crc ^= *p++;
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((0u - (crc & 1u)) & 0xedb88320u);
    }
    return crc;
}

int vfs_open(const char *p, int f) { (void)p; (void)f; offset = 0; return 1; }
int vfs_close(int fd) { (void)fd; CHECK(!locked); ++closed; return 0; }
int vfs_lseek(int fd, int32_t off, int whence)
{
    (void)fd;
    offset = whence == SEEK_END ? sizeof fixture : (unsigned)off;
    return (int)offset;
}
int vfs_read(int fd, void *buf, uint32_t n)
{
    (void)fd;
    if (relocation_case) {
        if (offset == sizeof fixture.h && n == sizeof relocation_text) {
            memcpy(buf, relocation_text, n);
        } else if (offset == sizeof fixture.h + sizeof relocation_text && n == 4) {
            ++relocation_reads;
            /* Simulate storage that presents different bytes on a second read. */
            uint32_t off = relocation_case == 3 ? ~0u :
                           (relocation_case == 1) == (relocation_reads == 1) ? 4u : 0u;
            memcpy(buf, &off, n);
        } else return SYS_EIO;
        offset += n;
        return (int)n;
    }
    if (n > sizeof fixture - offset) n = sizeof fixture - offset;
    if (offset == sizeof fixture.h && n == sizeof fixture.text) ++text_reads;
    memcpy(buf, (uint8_t *)&fixture + offset, n);
    offset += n;
    return (int)n;
}

void xip_lock(void)
{
    CHECK(!locked);
    /* At this point another loader may hold the lock and need all remaining
     * heap space to grow its image for RAM fallback. This waiter must not
     * have allocated any of that space. */
    CHECK(!allocated);
    locked = 1;
}
void xip_unlock(void) { CHECK(locked); locked = 0; }
void *kmalloc(size_t size)
{
    CHECK(locked && !allocated && size <= sizeof heap);
    if (fail_alloc || (fail_fallback && size > sizeof(struct loaded_image) + 4)) return 0;
    allocated = (unsigned)size;
    return heap.buf;
}
void kfree(void *p) { if (p) { CHECK(p == heap.buf && allocated); allocated = 0; } }
int kmem_grow(void *p, size_t size)
{
    CHECK(locked && p == heap.buf && allocated && size <= sizeof heap);
    if (fail_fallback) return -1;
    allocated = (unsigned)size;
    return 0;
}
int xip_blocked(void) { return blocked; }
uint32_t xip_base(void) { return 0; }
const uint8_t *xip_find_at(uint32_t crc, uint32_t size, uint32_t slot, uint32_t kind)
{
    (void)crc; (void)size; (void)slot; (void)kind;
    CHECK(locked && allocated);
    ++probes;
    return cold_aprom == 2 ? (const uint8_t *)(uintptr_t)0x1c020 : 0;
}
uint32_t xip_begin_at(uint32_t size, uint32_t slot)
{ (void)size; (void)slot; CHECK(locked && allocated); ++begins; return cold_aprom == 1 ? 0x1c020 : 0; }
int xip_write(uint32_t addr, const uint32_t *p, uint32_t n)
{ CHECK(cold_aprom == 1 && addr == 0x1c020 && n == 1 && *p == fixture.text); return 0; }
int xip_commit_as(uint32_t addr, uint32_t size, uint32_t crc, uint32_t kind)
{ (void)kind; CHECK(cold_aprom == 1 && addr == 0x1c020 && size == 4 && crc == fixture.h.text_crc); return 0; }
static int cache_matches = 1;
uint32_t xip_menu_slot(uint32_t size) { (void)size; return 0x1c000; }
uint32_t xip_shell_slot(uint32_t size) { (void)size; return 0x1c000; }
uint32_t xip_service_slot(uint32_t size, int telnet) { (void)size; (void)telnet; return 0x1c000; }
int xip_matches(uint32_t addr, const void *bytes, uint32_t n)
{
    CHECK(addr == 0x1c020 && n == 4 && !memcmp(bytes, &fixture.text, 4));
    return cache_matches;
}
void xip_register(struct loaded_image *p) { CHECK(locked && allocated && (p->slot == (cold_aprom ? 0x1c000u : 0u))); }
int xip_kernel_code(uint32_t pc) { (void)pc; return 0; }
void xip_release(struct loaded_image *p) { kfree(p); }
int spawn_child(const struct nn_spawn *r, struct loaded_image *p, struct task **paused)
{
    (void)paused;
    CHECK(!locked && allocated && !p->slot && r->stack == DEFAULT_STACK);
    const uint8_t *sb = (const uint8_t *)(p + 1);
    CHECK(sb[0] == 0 && sb[3] == 0);
    CHECK(!memcmp(sb + 4, &fixture.text, sizeof fixture.text));
    ++spawns;
    if (fail_spawn) return SYS_ENOMEM;
    xip_release(p);
    return 2;
}

static struct task shell = { .stack_size = 1152 };
struct task *task_self(void) { return &shell; }
int arch_call_sb(int (*fn)(int, char **, const void *), int argc, char **argv, void *sb)
{
    CHECK(fn && sb && shell.image && shell.image->refs == 1);
    CHECK_EQ_INT(argc, 2);
    CHECK(!strcmp(argv[0], "nsh") && !strcmp(argv[1], "--boot") && !argv[2]);
    return -17;
}

int main(void)
{
    fixture.text = 0x12345678;
    fixture.h = (struct nxe_header){ .magic = NXE_MAGIC, .version = NXE_VERSION,
        .text = 4, .entry = 1, .bss = 4, .text_crc = ~lfs_crc(~0u, &fixture.text, 4) };
    fixture.h.data_crc = ~lfs_crc(~0u, &fixture.h, offsetof(struct nxe_header, data_crc));
    char *argv[] = { "fixture.nxe", 0 };
    struct nn_exec req = { .path = argv[0], .argv = argv, .argc = 1, .fd_in = -1, .fd_out = -1 };
    fail_alloc = 1;
    CHECK_EQ_INT(exec_program(&req), SYS_ENOMEM);
    CHECK_EQ_INT(probes, 0);
    CHECK_EQ_INT(closed, 1);
    CHECK(!locked && !allocated);
    fail_alloc = 0;
    CHECK_EQ_INT(exec_program(&req), 2);
    CHECK_EQ_INT(probes, 1);
    CHECK_EQ_INT(closed, 2);
    CHECK(!locked && !allocated);
    struct exec_image image;
    CHECK_EQ_INT(exec_load(req.path, &image), 0);
    CHECK_EQ_INT(spawns, 1);     /* worker does not create a child or its stack */
    CHECK_EQ_INT(closed, 3);
    CHECK(image.block && allocated && !locked);
    CHECK_EQ_INT(exec_start(&image, 0, 0), SYS_EINVAL);
    CHECK(!image.block && !allocated);
    CHECK_EQ_INT(spawns, 1);
    CHECK_EQ_INT(exec_load(req.path, &image), 0);
    fail_spawn = 1;
    CHECK_EQ_INT(exec_start(&image, &req, 0), SYS_ENOMEM);
    CHECK(!image.block && !allocated);   /* failed child doesn't pin APROM/RAM */
    CHECK_EQ_INT(spawns, 2);
    fail_fallback = blocked = 1;
    CHECK_EQ_INT(exec_load(req.path, &image), EXEC_XIP_BUSY);
    CHECK_EQ_INT(exec_program(&req), SYS_ENOMEM);
    blocked = 0;
    CHECK_EQ_INT(exec_load(req.path, &image), SYS_ENOMEM);
    fail_fallback = 0;
    CHECK(!allocated && !locked);
    fixture.h.stack = 1536;
    fixture.h.data_crc = ~lfs_crc(~0u, &fixture.h, offsetof(struct nxe_header, data_crc));
    CHECK_EQ_INT(exec_shell(1, 0), SYS_ENOMEM);
    CHECK(!shell.image && !allocated);
    fixture.h.stack = 1152;
    fixture.h.data_crc = ~lfs_crc(~0u, &fixture.h, offsetof(struct nxe_header, data_crc));
    int status = 0;
    CHECK_EQ_INT(exec_shell(1, &status), 0);
    CHECK_EQ_INT(status, -17);
    CHECK(shell.image && allocated && shell.image->refs == 1);
    CHECK_EQ_INT(exec_shell(0, 0), SYS_EINVAL);
    xip_release(shell.image);
    /* Simulated storage corruption has the original file length. It must
     * fail before even requesting space, not just avoid committing it. */
    unsigned before = begins;
    fixture.h.data_crc ^= 1;
    CHECK_EQ_INT(exec_load(req.path, &image), SYS_ENOEXEC);
    CHECK_EQ_INT(begins, before);
    fixture.h.data_crc ^= 1;
    fixture.text ^= 1;
    CHECK_EQ_INT(exec_load(req.path, &image), SYS_ENOEXEC);
    CHECK_EQ_INT(begins, before);
    fixture.text ^= 1;
    cold_aprom = 1; text_reads = 0;
    CHECK_EQ_INT(exec_load(req.path, &image), 0);
    CHECK_EQ_INT(begins, before + 1);
    CHECK_EQ_INT(text_reads, 2);
    xip_release(image.block);
    cold_aprom = 2; text_reads = 0;
    CHECK_EQ_INT(exec_load(req.path, &image), 0);
    CHECK_EQ_INT(text_reads, 1);     /* source and APROM are both checked */
    CHECK_EQ_INT(begins, before + 1);
    xip_release(image.block);
    /* A normal cached image whose backing file suffered storage corruption
     * must not be reported as a good load or evict another cache slot. */
    fixture.text ^= 1;
    CHECK_EQ_INT(exec_load(req.path, &image), SYS_ENOEXEC);
    CHECK_EQ_INT(begins, before + 1);
    CHECK(!locked && !allocated);
    fixture.text ^= 1;
    struct nxe_header rel = { .text = sizeof relocation_text, .text_relocs = 1 };
    uint32_t off = 4, rendered[2];
    rel.text_crc = ~lfs_crc(lfs_crc(~0u, relocation_text, sizeof relocation_text), &off, 4);
    relocation_case = 1;
    struct file_at file = { 1, ~0u };
    CHECK_EQ_INT(load_text(&file, &rel, 0x1000, (uint8_t *)rendered, 0), 0);
    CHECK_EQ_INT(relocation_reads, 1);
    CHECK_EQ_INT(rendered[0], relocation_text[0]);
    CHECK_EQ_INT(rendered[1], relocation_text[1] + 0x1000);
    relocation_case = 2;
    relocation_reads = 0;
    CHECK_EQ_INT(load_text(&file, &rel, 0, 0, 0), SYS_ENOEXEC);
    CHECK_EQ_INT(relocation_reads, 1);
    relocation_case = 3;
    off = ~0u;
    rel.text_crc = ~lfs_crc(lfs_crc(~0u, relocation_text, sizeof relocation_text), &off, 4);
    CHECK_EQ_INT(load_text(&file, &rel, 0, 0, 0), SYS_ENOEXEC);
    relocation_case = 0;
    blocked = 0;
    fixture.h.magic = NXE_TELNET_MAGIC;
    fixture.h.data_crc = ~lfs_crc(~0u, &fixture.h, offsetof(struct nxe_header, data_crc));
    CHECK_EQ_INT(exec_load(req.path, &image), SYS_ENOEXEC);
    CHECK_EQ_INT(exec_load_telnet(req.path, &image), SYS_ENOEXEC); /* bss not allowed */
    fixture.h.bss = 0;
    fixture.h.stack = 0;
    fixture.h.data_crc = ~lfs_crc(~0u, &fixture.h, offsetof(struct nxe_header, data_crc));
    cold_aprom = 0;
    CHECK_EQ_INT(exec_load_telnet(req.path, &image), SYS_ENOMEM); /* never fall back to RAM */
    CHECK(!allocated && !locked);
    cold_aprom = 1;
    CHECK_EQ_INT(exec_load_telnet(req.path, &image), 0);
    CHECK_EQ_INT(image.block->kernel_text, fixture.h.text);
    xip_release(image.block);
    CHECK(!allocated && !locked);

    CHECK_EQ_INT(exec_load_http(req.path, &image), SYS_ENOEXEC);
    fixture.h.magic = NXE_HTTPD2_MAGIC;
    fixture.h.data_crc = ~lfs_crc(~0u, &fixture.h, offsetof(struct nxe_header, data_crc));
    CHECK_EQ_INT(exec_load_telnet(req.path, &image), SYS_ENOEXEC);
    CHECK_EQ_INT(exec_load(req.path, &image), SYS_ENOEXEC);
    CHECK_EQ_INT(exec_load_http(req.path, &image), 0);
    CHECK_EQ_INT(image.block->kernel_text, fixture.h.text);
    xip_release(image.block);
    CHECK(!allocated && !locked);

    cold_aprom = 2;
    CHECK_EQ_INT(exec_load_http(req.path, &image), 0);
    xip_release(image.block);
    cache_matches = 0;
    CHECK_EQ_INT(exec_load_http(req.path, &image), SYS_ENOMEM);
    CHECK(!allocated && !locked);

    return check_summary("test_exec");
}
