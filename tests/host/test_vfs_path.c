/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../../fs/vfs.h"
#include "check.h"
#include <string.h>

int main(void)
{
    char b[32] = "guard";
    CHECK_EQ_INT(vfs_abspath("/home", "a", b, 0), SYS_ENAMETOOLONG);
    CHECK(!strcmp(b, "guard"));
    CHECK_EQ_INT(vfs_abspath("/", "/", b, 1), SYS_ENAMETOOLONG);
    CHECK(!strcmp(b, "guard"));
    CHECK_EQ_INT(vfs_abspath("/", 0, b, sizeof b), SYS_ENOENT);
    CHECK_EQ_INT(vfs_abspath("/home", "", b, sizeof b), SYS_ENOENT);
    CHECK_EQ_INT(vfs_abspath("/home/a", "../b/./c", b, sizeof b), 9);
    CHECK(!strcmp(b, "/home/b/c"));
    CHECK_EQ_INT(vfs_abspath("/home", "/../../", b, sizeof b), 1);
    CHECK(!strcmp(b, "/"));
    return check_summary("test_vfs_path");
}
