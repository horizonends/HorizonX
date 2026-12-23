// SPDX-License-Identifier: MIT
// This executable must run in the private directory created by run-linux.py.
#include "sodiumx.h"
#include "dash_fileops.h"
#include <stdio.h>
#include <errno.h>
#include <unistd.h>

static bool fail_copy, fail_swap, fail_restore, add_file, edit_file, fail_read;
static char recovery[DASH_MAX_PATH];

static void put(const char *path, const char *text)
{
    FILE *fp = fopen(path, "wb");
    assert(fp && fputs(text, fp) >= 0 && !fclose(fp));
}

static void check(const char *path, const char *text)
{
    char buf[80] = {0};
    FILE *fp = fopen(path, "rb");
    assert(fp && fread(buf, 1, sizeof(buf), fp) == strlen(text));
    assert(!strcmp(buf, text) && !fclose(fp));
}

int __real_CopyFileA(const char *, const char *, int);
int __wrap_CopyFileA(const char *from, const char *to, int exclusive)
{
    int ok = __real_CopyFileA(from, to, exclusive);
    if (add_file) put("src/new", "not in the copy");
    if (edit_file) put("src/sub/file", "a newer version");
    return ok && !fail_copy;
}

int __real_MoveFileA(const char *, const char *);
int __wrap_MoveFileA(const char *from, const char *to)
{
    if ((fail_swap && strstr(from, "\\new")) || (fail_restore && strstr(from, "\\old")))
        return 0;
    return __real_MoveFileA(from, to);
}

int __real_FindNextFileA(void *, WIN32_FIND_DATA *);
int __wrap_FindNextFileA(void *dir, WIN32_FIND_DATA *data)
{
    if (fail_read)
    {
        errno = EIO;
        return 0;
    }
    return __real_FindNextFileA(dir, data);
}

int main(void)
{
    char exe[DASH_MAX_PATH], parent[DASH_MAX_PATH];
    assert(dash_fs_running_path(exe, sizeof(exe)) && dash_fs_parent(exe, parent, sizeof(parent)));
    assert(dash_fs_protect_level(exe) == DASH_FS_BLOCK);
    assert(dash_fs_protect_level(parent) == DASH_FS_BLOCK);
    assert(dash_fs_mkdir("src") && dash_fs_mkdir("src/sub") && dash_fs_mkdir("dst"));
    put("src/sub/file", "original");
    put("dst/keep", "old destination");
    assert(!symlink("src", "alias"));
    assert(!dash_fs_disjoint("src", "alias/sub"));
    assert(!dash_fs_disjoint("src/sub", "alias"));
    assert(!dash_fs_disjoint("src", "./src"));
    assert(dash_fs_disjoint("src", "src2"));
    assert(dash_fs_transfer("src/sub", "src", true, true, recovery) == DASH_TRANSFER_FAILED);
    assert(dash_fs_transfer("src", "src/sub", false, true, recovery) == DASH_TRANSFER_FAILED);
    assert(dash_fs_transfer("src", "dst", true, false, recovery) == DASH_TRANSFER_FAILED);
    fail_read = true;
    assert(dash_fs_transfer("src", "dst", true, true, recovery) == DASH_TRANSFER_FAILED);
    fail_read = false;
    fail_copy = true;
    assert(dash_fs_transfer("src", "dst", true, true, recovery) == DASH_TRANSFER_FAILED);
    fail_copy = false;
    fail_swap = true;
    assert(dash_fs_transfer("src", "dst", true, true, recovery) == DASH_TRANSFER_FAILED);
    check("src/sub/file", "original");
    check("dst/keep", "old destination");
    assert(!dash_fs_exists("hx-paste-0"));
    fail_restore = true;
    assert(dash_fs_transfer("src", "dst", true, true, recovery) == DASH_TRANSFER_RECOVER);
    assert(dash_fs_exists(recovery));
    fail_swap = fail_restore = false;
    assert(MoveFileA(recovery, "dst"));
    check("dst/keep", "old destination");
    assert(dash_fs_delete("hx-paste-0"));
    edit_file = true;
    assert(dash_fs_transfer("src", "dst", true, true, recovery) == DASH_TRANSFER_FAILED);
    edit_file = false;
    check("src/sub/file", "a newer version");
    check("dst/keep", "old destination");
    add_file = true;
    assert(dash_fs_transfer("src", "dst", true, true, recovery) == DASH_TRANSFER_SOURCE_REMAINS);
    add_file = false;
    check("dst/sub/file", "a newer version");
    check("src/new", "not in the copy");
    assert(!dash_fs_exists("dst/keep") && !dash_fs_exists("dst/new"));
    assert(dash_fs_transfer("src", "dst", true, true, recovery) == DASH_TRANSFER_OK);
    check("dst/new", "not in the copy");
    assert(!dash_fs_exists("src") && !dash_fs_exists("hx-paste-0"));
    assert(dash_fs_copy("dst", "copy") && dash_fs_move("copy", "moved"));
    check("moved/new", "not in the copy");
    puts("File transfer regression checks passed");
    return 0;
}
