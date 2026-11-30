#include "nnnix.h"
int main(int argc, char **argv)
{
    (void)argc; (void)argv;
    const char *missing = "/usb/RV20MISS.TMP", *path = "/usb/RV20FLAG.BIN";
    struct nn_stat st;
    if (sys_stat(missing, &st) != SYS_ENOENT || sys_stat(path, &st) != SYS_ENOENT) return 2;
    unsigned checks = 0, failed = 0;
#define VERIFY(c) do { ++checks; if (!(c)) ++failed; } while (0)
    int fd = sys_open(missing, O_RDONLY | O_CREAT | O_DIRECTORY);
    VERIFY(fd == SYS_ENOENT);
    if (fd >= 0) sys_close(fd);
    VERIFY(sys_stat(missing, &st) == SYS_ENOENT);
    fd = sys_open(path, O_RDWR | O_CREAT | O_EXCL);
    VERIFY(fd >= 0);
    if (fd >= 0) {
        VERIFY(sys_write(fd, "test", 4) == 4);
        VERIFY(sys_lseek(fd, 0, SEEK_SET) == 0);
        char b[4];
        VERIFY(sys_read(fd, b, 4) == 4 && !memcmp(b, "test", 4));
        VERIFY(sys_close(fd) == 0);
    }
    VERIFY(sys_stat(path, &st) == 0 && st.size == 4 && st.type == NN_TYPE_FILE);
    fd = sys_open(path, O_RDONLY | O_DIRECTORY);
    VERIFY(fd == SYS_ENOTDIR);
    if (fd >= 0) sys_close(fd);
    fd = sys_open("/usb", O_RDONLY | O_DIRECTORY);
    VERIFY(fd >= 0);
    if (fd >= 0) {
        struct nn_dirent de;
        int e, found = 0;
        while ((e = sys_readdir(fd, &de)) > 0)
            if (!strcmp(de.name, "rv20flag.bin")) found = de.size == 4 && de.type == NN_TYPE_FILE;
        VERIFY(e == 0 && found);
        VERIFY(sys_close(fd) == 0);
    }
    struct nn_statfs fs;
    VERIFY(sys_statfs("/usb", &fs) == 0 && fs.block_size == 512 && fs.blocks && fs.free_blocks <= fs.blocks);
    VERIFY(sys_unlink(path) == 0);
    if (!sys_stat(missing, &st)) sys_unlink(missing);
    printf("usbflags: %u checks, %u failed\n", checks, failed);
    return failed ? 1 : 0;
}
