// SPDX-License-Identifier: MIT
// Copy, move, rename, and delete for the HorizonX file manager.
// Paths use backslashes, matching the existing file browser.

#include "sodiumx.h"
#include "dash_fileops.h"

#ifdef NXDK
#include <windows.h>
#include <xboxkrnl/xboxkrnl.h>
#else
#include <unistd.h>
#endif

#ifndef INVALID_FILE_ATTRIBUTES
#define INVALID_FILE_ATTRIBUTES ((DWORD)0xFFFFFFFF)
#endif

static void path_norm_slash(char *path)
{
    for (; path && *path; path++)
    {
        if (*path == '/')
            *path = '\\';
    }
}

static void path_trim_slash(char *path)
{
    size_t n;
    if (path == NULL)
        return;
    n = strlen(path);
    while (n > 0 && (path[n - 1] == '\\' || path[n - 1] == '/'))
    {
        /* Keep "E:\" style roots as "E:" */
        if (n == 3 && path[1] == ':')
            break;
        path[--n] = '\0';
    }
}

static bool path_equal(const char *a, const char *b)
{
    if (a == NULL || b == NULL)
        return false;
    while (*a && *b)
    {
        char ca = (*a == '/') ? '\\' : *a;
        char cb = (*b == '/') ? '\\' : *b;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
        if (ca != cb)
            return false;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static bool path_is_prefix(const char *parent, const char *child)
{
    size_t i = 0;
    if (parent == NULL || child == NULL || parent[0] == '\0')
        return false;
    while (parent[i])
    {
        char ca = (parent[i] == '/') ? '\\' : parent[i];
        char cb = (child[i] == '/') ? '\\' : child[i];
        if (cb == '\0')
            return false;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
        if (ca != cb)
            return false;
        i++;
    }
    return child[i] == '\0' || child[i] == '\\' || child[i] == '/';
}

bool dash_fs_join(char *out, size_t out_len, const char *dir, const char *name)
{
    size_t dir_len;
    size_t name_len;
    int need_slash;

    if (out == NULL || out_len == 0 || name == NULL || name[0] == '\0')
        return false;

    if (dir == NULL || dir[0] == '\0')
    {
        if (strlen(name) + 1 > out_len)
            return false;
        strcpy(out, name);
        path_norm_slash(out);
        return true;
    }

    dir_len = strlen(dir);
    name_len = strlen(name);
    need_slash = !(dir[dir_len - 1] == '\\' || dir[dir_len - 1] == '/');
    if (dir_len + (need_slash ? 1 : 0) + name_len + 1 > out_len)
        return false;

    strcpy(out, dir);
    if (need_slash)
        strcat(out, "\\");
    strcat(out, name);
    path_norm_slash(out);
    return true;
}

bool dash_fs_is_root(const char *path)
{
    if (path == NULL || path[0] == '\0')
        return true;
    if (strcmp(path, ".") == 0 || strcmp(path, ".\\") == 0 || strcmp(path, "./") == 0)
        return true;
    return false;
}

bool dash_fs_is_drive_root(const char *path)
{
    size_t n;
    if (path == NULL)
        return false;
    n = strlen(path);
    if (n == 2 && path[1] == ':')
        return true;
    if (n == 3 && path[1] == ':' && (path[2] == '\\' || path[2] == '/'))
        return true;
    return false;
}

const char *dash_fs_basename(const char *path)
{
    const char *base;
    const char *p;
    if (path == NULL || path[0] == '\0')
        return "";
    base = path;
    for (p = path; *p; p++)
    {
        if (*p == '\\' || *p == '/')
            base = p + 1;
    }
    return base;
}

bool dash_fs_parent(const char *path, char *out, size_t out_len)
{
    char tmp[DASH_MAX_PATH];
    char *slash;

    if (path == NULL || out == NULL || out_len == 0)
        return false;
    if (dash_fs_is_root(path))
        return false;

    strncpy(tmp, path, sizeof(tmp) - 1);
    tmp[sizeof(tmp) - 1] = '\0';
    path_norm_slash(tmp);
    path_trim_slash(tmp);

    if (dash_fs_is_drive_root(tmp))
    {
#ifdef NXDK
        if (out_len < 1)
            return false;
        out[0] = '\0';
        return true;
#else
        if (strlen(DASH_ROOT_PATH) + 1 > out_len)
            return false;
        strcpy(out, DASH_ROOT_PATH);
        return true;
#endif
    }

    slash = strrchr(tmp, '\\');
    if (slash == NULL)
    {
        if (strlen(DASH_ROOT_PATH) + 1 > out_len)
            return false;
        strcpy(out, DASH_ROOT_PATH);
        return true;
    }

    *slash = '\0';
    if (tmp[0] == '\0')
    {
        if (strlen(DASH_ROOT_PATH) + 1 > out_len)
            return false;
        strcpy(out, DASH_ROOT_PATH);
        return true;
    }
    if (strlen(tmp) == 2 && tmp[1] == ':')
    {
        /* E:\Games -> E: */
    }
    if (strlen(tmp) + 1 > out_len)
        return false;
    strcpy(out, tmp);
    return true;
}

bool dash_fs_exists(const char *path)
{
    DWORD attr;
    if (path == NULL || path[0] == '\0')
        return false;
    attr = GetFileAttributes(path);
    return attr != INVALID_FILE_ATTRIBUTES;
}

bool dash_fs_is_dir(const char *path)
{
    DWORD attr;
    if (path == NULL || path[0] == '\0')
        return true;
    attr = GetFileAttributes(path);
    if (attr == INVALID_FILE_ATTRIBUTES)
        return false;
    return (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

bool dash_fs_valid_name(const char *name)
{
    size_t n;
    size_t i;
    if (name == NULL || name[0] == '\0')
        return false;
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
        return false;
    n = strlen(name);
#ifdef NXDK
    if (n > 42)
        return false;
#else
    if (n > 200)
        return false;
#endif
    if (name[0] == ' ' || name[n - 1] == ' ' || name[n - 1] == '.')
        return false;
    for (i = 0; i < n; i++)
    {
        unsigned char c = (unsigned char)name[i];
        if (c < 32)
            return false;
        if (strchr("\"*+,/:;<=>?\\|", name[i]) != NULL)
            return false;
    }
    return true;
}

#ifdef NXDK
static char partition_drive(int partition)
{
    switch (partition)
    {
    case 1: return 'E';
    case 2: return 'C';
    case 3: return 'X';
    case 4: return 'Y';
    case 5: return 'Z';
    case 6: return 'F';
    case 7: return 'G';
    default: return '\0';
    }
}

static bool running_dashboard_path(char *out, size_t out_len)
{
    char raw[DASH_MAX_PATH];
    USHORT len;
    const char *prefix = "\\Device\\Harddisk0\\Partition";
    int partition = 0;
    const char *rest;
    char drive;

    if (out == NULL || out_len < 4)
        return false;
    out[0] = '\0';

    if (XeImageFileName->Buffer == NULL || XeImageFileName->Length == 0)
        return false;

    len = XeImageFileName->Length;
    if (len >= sizeof(raw))
        len = sizeof(raw) - 1;
    memcpy(raw, XeImageFileName->Buffer, len);
    raw[len] = '\0';
    path_norm_slash(raw);

    if (strchr(raw, ':') != NULL)
    {
        if (strlen(raw) + 1 > out_len)
            return false;
        strcpy(out, raw);
        return true;
    }

    if (strncmp(raw, prefix, strlen(prefix)) != 0)
        return false;
    rest = raw + strlen(prefix);
    while (*rest >= '0' && *rest <= '9')
    {
        partition = partition * 10 + (*rest - '0');
        rest++;
    }
    drive = partition_drive(partition);
    if (drive == '\0')
        return false;
    if (*rest == '\\')
        rest++;
    if (strlen(rest) + 4 > out_len)
        return false;
    out[0] = drive;
    out[1] = ':';
    out[2] = '\\';
    strcpy(out + 3, rest);
    return true;
}
#else
static bool running_dashboard_path(char *out, size_t out_len)
{
    ssize_t n;
    if (out == NULL || out_len < 2)
        return false;
    n = readlink("/proc/self/exe", out, out_len - 1);
    if (n <= 0)
        return false;
    out[n] = '\0';
    path_norm_slash(out);
    return true;
}
#endif

int dash_fs_protect_level(const char *path)
{
    char running[DASH_MAX_PATH];
    char running_dir[DASH_MAX_PATH];
#ifdef NXDK
    const char *config_dir = "E:\\UDATA\\SodiumX";
#endif

    if (path == NULL || path[0] == '\0')
        return DASH_FS_OK;

    if (running_dashboard_path(running, sizeof(running)))
    {
        if (path_equal(path, running))
            return DASH_FS_BLOCK;
        if (dash_fs_parent(running, running_dir, sizeof(running_dir)))
        {
            if (path_equal(path, running_dir) || path_is_prefix(path, running))
                return DASH_FS_BLOCK;
        }
        else if (path_is_prefix(path, running))
        {
            return DASH_FS_BLOCK;
        }
    }

#ifdef NXDK
    if (path_equal(path, config_dir) || path_is_prefix(config_dir, path) || path_is_prefix(path, config_dir))
        return DASH_FS_WARN;
#else
    if (path_equal(path, "sodiumx.db") || path_equal(path, "sodiumx.toml") ||
        path_equal(dash_fs_basename(path), "sodiumx.db") ||
        path_equal(dash_fs_basename(path), "sodiumx.toml"))
        return DASH_FS_WARN;
#endif
    return DASH_FS_OK;
}

typedef struct fs_name
{
    char name[DASH_MAX_PATH];
    int is_dir;
    struct fs_name *next;
} fs_name_t;

static fs_name_t *list_names(const char *dir)
{
    WIN32_FIND_DATA findData;
    HANDLE hFind;
    char search[DASH_MAX_PATH];
    fs_name_t *head = NULL;
    fs_name_t *tail = NULL;

    if (!dash_fs_join(search, sizeof(search), dir, "*"))
        return NULL;

    hFind = FindFirstFileA(search, &findData);
    if (hFind == INVALID_HANDLE_VALUE)
        return NULL;

    do
    {
        fs_name_t *node;
        if (strcmp(findData.cFileName, ".") == 0 || strcmp(findData.cFileName, "..") == 0)
            continue;
        node = lv_mem_alloc(sizeof(fs_name_t));
        if (node == NULL)
            break;
        strncpy(node->name, findData.cFileName, sizeof(node->name) - 1);
        node->name[sizeof(node->name) - 1] = '\0';
        node->is_dir = (findData.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0;
        node->next = NULL;
        if (tail)
            tail->next = node;
        else
            head = node;
        tail = node;
    } while (FindNextFileA(hFind, &findData) != 0);

    FindClose(hFind);
    return head;
}

static void free_names(fs_name_t *head)
{
    while (head)
    {
        fs_name_t *next = head->next;
        lv_mem_free(head);
        head = next;
    }
}

bool dash_fs_mkdir(const char *path)
{
    if (path == NULL || path[0] == '\0')
        return false;
    if (dash_fs_exists(path))
        return dash_fs_is_dir(path);
    return CreateDirectoryA(path, NULL) != 0;
}

bool dash_fs_delete(const char *path)
{
    fs_name_t *names;
    fs_name_t *it;

    if (path == NULL || path[0] == '\0' || dash_fs_is_root(path) || dash_fs_is_drive_root(path))
        return false;
    if (dash_fs_protect_level(path) == DASH_FS_BLOCK)
        return false;
    if (!dash_fs_exists(path))
        return false;

    if (!dash_fs_is_dir(path))
        return DeleteFileA(path) != 0;

    names = list_names(path);
    for (it = names; it; it = it->next)
    {
        char child[DASH_MAX_PATH];
        if (!dash_fs_join(child, sizeof(child), path, it->name))
        {
            free_names(names);
            return false;
        }
        if (!dash_fs_delete(child))
        {
            free_names(names);
            return false;
        }
    }
    free_names(names);
    return RemoveDirectoryA(path) != 0;
}

static bool copy_file(const char *src, const char *dst)
{
    return CopyFileA(src, dst, FALSE) != 0;
}

bool dash_fs_copy(const char *src, const char *dst)
{
    fs_name_t *names;
    fs_name_t *it;

    if (src == NULL || dst == NULL || src[0] == '\0' || dst[0] == '\0')
        return false;
    if (path_equal(src, dst) || path_is_prefix(src, dst))
        return false;
    if (!dash_fs_exists(src))
        return false;
    if (dash_fs_exists(dst))
        return false;

    if (!dash_fs_is_dir(src))
        return copy_file(src, dst);

    if (!dash_fs_mkdir(dst))
        return false;

    names = list_names(src);
    for (it = names; it; it = it->next)
    {
        char child_src[DASH_MAX_PATH];
        char child_dst[DASH_MAX_PATH];
        if (!dash_fs_join(child_src, sizeof(child_src), src, it->name) ||
            !dash_fs_join(child_dst, sizeof(child_dst), dst, it->name) ||
            !dash_fs_copy(child_src, child_dst))
        {
            free_names(names);
            return false;
        }
    }
    free_names(names);
    return true;
}

bool dash_fs_move(const char *src, const char *dst)
{
    if (src == NULL || dst == NULL)
        return false;
    if (path_equal(src, dst))
        return true;
    if (path_is_prefix(src, dst))
        return false;
    if (dash_fs_protect_level(src) == DASH_FS_BLOCK)
        return false;
    if (!dash_fs_exists(src) || dash_fs_exists(dst))
        return false;

    if (MoveFileA(src, dst))
        return true;

    if (!dash_fs_copy(src, dst))
        return false;
    if (!dash_fs_delete(src))
        return false;
    return true;
}

bool dash_fs_rename(const char *path, const char *new_name, char *out_path, size_t out_len)
{
    char parent[DASH_MAX_PATH];
    char dest[DASH_MAX_PATH];

    if (path == NULL || !dash_fs_valid_name(new_name))
        return false;
    if (dash_fs_is_root(path) || dash_fs_is_drive_root(path))
        return false;
    if (dash_fs_protect_level(path) == DASH_FS_BLOCK)
        return false;
    if (!dash_fs_parent(path, parent, sizeof(parent)))
        return false;
    if (!dash_fs_join(dest, sizeof(dest), parent, new_name))
        return false;
    if (path_equal(path, dest))
    {
        if (out_path && out_len)
        {
            strncpy(out_path, dest, out_len - 1);
            out_path[out_len - 1] = '\0';
        }
        return true;
    }
    if (dash_fs_exists(dest))
        return false;
    if (!MoveFileA(path, dest))
        return false;
    if (out_path && out_len)
    {
        strncpy(out_path, dest, out_len - 1);
        out_path[out_len - 1] = '\0';
    }
    return true;
}
