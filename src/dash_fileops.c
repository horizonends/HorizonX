// SPDX-License-Identifier: MIT
// Copy, move, rename, and delete for the HorizonX file manager.
// Paths use backslashes, matching the existing file browser.

#include "sodiumx.h"
#include "dash_fileops.h"

#include <stdlib.h>
#include <stdio.h>
#ifdef NXDK
#include <windows.h>
#include <winerror.h>
#include <xboxkrnl/xboxkrnl.h>
#elif !defined(_WIN32)
#include <errno.h>
#include <sys/stat.h>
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
    if (dash_fs_is_root(path) || strlen(path) >= sizeof(tmp))
        return false;

    strcpy(tmp, path);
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
    case 8: return 'R';
    case 9: return 'S';
    case 10: return 'V';
    case 11: return 'W';
    case 12: return 'A';
    case 13: return 'B';
    case 14: return 'P';
    default: return '\0';
    }
}

bool dash_fs_running_path(char *out, size_t out_len)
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
        return false;
    memcpy(raw, XeImageFileName->Buffer, len);
    raw[len] = '\0';
    path_norm_slash(raw);

    rest = !strncmp(raw, "\\??\\", 4) ? raw + 4 : raw;
    if (rest[0] && rest[1] == ':' && rest[2] == '\\')
    {
        if (strlen(rest) + 1 > out_len)
            return false;
        strcpy(out, rest);
        return true;
    }

    if (!SDL_strncasecmp(raw, "\\Device\\CdRom0\\", 15))
    {
        if (strlen(raw + 15) + 4 > out_len) return false;
        strcpy(out, "D:\\");
        strcat(out, raw + 15);
        return true;
    }
    if (SDL_strncasecmp(raw, prefix, strlen(prefix)) != 0)
        return false;
    rest = raw + strlen(prefix);
    while (*rest >= '0' && *rest <= '9')
    {
        if (partition > 1) return false;
        partition = partition * 10 + (*rest - '0');
        rest++;
    }
    drive = partition_drive(partition);
    if (drive == '\0' || *rest != '\\' || !rest[1])
        return false;
    rest++;
    if (strlen(rest) + 4 > out_len)
        return false;
    out[0] = drive;
    out[1] = ':';
    out[2] = '\\';
    strcpy(out + 3, rest);
    return true;
}
#elif defined(_WIN32)
bool dash_fs_running_path(char *out, size_t out_len)
{
    if (!out || out_len < 2) return false;
    DWORD n = GetModuleFileNameA(NULL, out, (DWORD)out_len);
    return n && n < out_len;
}
#else
bool dash_fs_running_path(char *out, size_t out_len)
{
    ssize_t n;
    if (out == NULL || out_len < 2)
        return false;
    n = readlink("/proc/self/exe", out, out_len - 1);
    if (n <= 0 || (size_t)n == out_len - 1)
        return false;
    out[n] = '\0';
    path_norm_slash(out);
    return true;
}
#endif

/* Compare mounted device paths, so Q: and the physical partition cannot
 * name the same source or dashboard through two different drive letters. */
#define RESOLVED_PATH_LEN (DASH_MAX_PATH * 2)
static bool resolve_path(const char *path, char *out)
{
    if (!path || !*path || strlen(path) >= DASH_MAX_PATH)
        return false;
#ifdef NXDK
    if (!path[0] || path[1] != ':' ||
        (path[2] && path[2] != '\\' && path[2] != '/'))
        return false;
    /* Only compare unambiguous absolute names. Do not allow a dot
     * component or a repeated separator to hide a protected ancestor. */
    for (const char *part = path + 2; *part; )
    {
        ++part;
        size_t len = strcspn(part, "\\/");
        if ((!len && *part) || (len == 1 && part[0] == '.') ||
            (len == 2 && part[0] == '.' && part[1] == '.'))
            return false;
        part += len;
    }
    char link[] = "\\??\\X:";
    link[4] = path[0];
    ANSI_STRING name;
    RtlInitAnsiString(&name, link);
    OBJECT_ATTRIBUTES attr;
    InitializeObjectAttributes(&attr, &name, OBJ_CASE_INSENSITIVE, NULL, NULL);
    HANDLE h;
    if (!NT_SUCCESS(NtOpenSymbolicLinkObject(&h, &attr)))
        return false;
    OBJECT_STRING target = { .Length = 0, .MaximumLength = DASH_MAX_PATH - 1, .Buffer = out };
    NTSTATUS status = NtQuerySymbolicLinkObject(h, &target, NULL);
    NtClose(h);
    if (!NT_SUCCESS(status) || target.Length == 0 || target.Length >= DASH_MAX_PATH)
        return false;
    out[target.Length] = '\0';
    path_trim_slash(out);
    strcat(out, path + 2);
#elif defined(_WIN32)
    DWORD n = GetFullPathNameA(path, RESOLVED_PATH_LEN, out, NULL);
    if (!n || n >= RESOLVED_PATH_LEN) return false;
#else
    char native[DASH_MAX_PATH];
    strcpy(native, path);
    for (char *p = native; *p; ++p)
        if (*p == '\\') *p = '/';
    const char *leaf = NULL;
    char *resolved = realpath(native, NULL);
    if (!resolved && errno == ENOENT)
    {
        char *slash = strrchr(native, '/');
        leaf = slash ? slash + 1 : native;
        if (slash) *slash = '\0';
        resolved = realpath(slash ? (native[0] ? native : "/") : ".", NULL);
    }
    if (!resolved) return false;
    bool ok = strlen(resolved) + (leaf ? strlen(leaf) + 1 : 0) < RESOLVED_PATH_LEN;
    if (ok)
    {
        strcpy(out, resolved);
        if (leaf)
        {
            if (strcmp(resolved, "/")) strcat(out, "/");
            strcat(out, leaf);
        }
    }
    free(resolved);
    if (!ok) return false;
#endif
    path_norm_slash(out);
    path_trim_slash(out);
    return out[0] != '\0';
}

bool dash_fs_disjoint(const char *src, const char *dst)
{
    char a[RESOLVED_PATH_LEN], b[RESOLVED_PATH_LEN];
    return resolve_path(src, a) && resolve_path(dst, b) &&
           !path_is_prefix(a, b) && !path_is_prefix(b, a);
}

int dash_fs_protect_level(const char *path)
{
    char running[DASH_MAX_PATH], exe[RESOLVED_PATH_LEN], item[RESOLVED_PATH_LEN];
    if (dash_fs_is_root(path) || dash_fs_is_drive_root(path) ||
        !dash_fs_running_path(running, sizeof(running)) ||
        !resolve_path(running, exe) || !resolve_path(path, item) ||
        path_is_prefix(item, exe))
        return DASH_FS_BLOCK;
#ifdef NXDK
    char config[RESOLVED_PATH_LEN];
    if (resolve_path("E:\\UDATA\\SodiumX", config) &&
        (path_is_prefix(config, item) || path_is_prefix(item, config)))
        return DASH_FS_WARN;
#else
    if (path_equal(dash_fs_basename(item), "sodiumx.db") ||
        path_equal(dash_fs_basename(item), "sodiumx.toml"))
        return DASH_FS_WARN;
#endif
    return DASH_FS_OK;
}

/* Capture exactly the tree the user asked to transfer. Never re-enumerate
 * the source for deletion after copying, since FTP can add files meanwhile. */
typedef struct {
    uint64_t size;
    uint64_t modified;
    uint64_t identity;
    bool directory;
} file_stamp_t;

typedef struct fs_entry {
    struct fs_entry *next;
    struct fs_entry *children;
    file_stamp_t stamp;
    char name[];
} fs_entry_t;

static bool read_stamp(const char *path, file_stamp_t *stamp)
{
#if defined(NXDK) || defined(_WIN32)
    WIN32_FILE_ATTRIBUTE_DATA data;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &data)) return false;
#ifdef FILE_ATTRIBUTE_REPARSE_POINT
    if (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) return false;
#endif
    stamp->directory = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    stamp->size = ((uint64_t)data.nFileSizeHigh << 32) | data.nFileSizeLow;
    stamp->modified = ((uint64_t)data.ftLastWriteTime.dwHighDateTime << 32) | data.ftLastWriteTime.dwLowDateTime;
    stamp->identity = ((uint64_t)data.ftCreationTime.dwHighDateTime << 32) | data.ftCreationTime.dwLowDateTime;
#else
    char native[DASH_MAX_PATH];
    if (strlen(path) >= sizeof(native)) return false;
    strcpy(native, path);
    for (char *p = native; *p; ++p)
        if (*p == '\\') *p = '/';
    struct stat st;
    if (lstat(native, &st) || (!S_ISDIR(st.st_mode) && !S_ISREG(st.st_mode))) return false;
    stamp->directory = S_ISDIR(st.st_mode);
    stamp->size = st.st_size;
    stamp->identity = st.st_ino;
#ifdef __APPLE__
    stamp->modified = (uint64_t)st.st_mtimespec.tv_sec * 1000000000 + st.st_mtimespec.tv_nsec;
#else
    stamp->modified = (uint64_t)st.st_mtim.tv_sec * 1000000000 + st.st_mtim.tv_nsec;
#endif
#endif
    return true;
}

bool dash_fs_matches_size(const char *path, unsigned long long size)
{
    file_stamp_t stamp;
    return read_stamp(path, &stamp) && !stamp.directory && stamp.size == size;
}

static bool unchanged(const char *path, const file_stamp_t *original)
{
    file_stamp_t now;
    return read_stamp(path, &now) && now.directory == original->directory &&
           now.identity == original->identity &&
           (now.directory || (now.size == original->size && now.modified == original->modified));
}

static void free_entries(fs_entry_t *list)
{
    while (list)
    {
        fs_entry_t *next = list->next;
        free_entries(list->children);
        free(list);
        list = next;
    }
}

static bool list_names(const char *dir, fs_entry_t **list)
{
    char search[DASH_MAX_PATH];
    WIN32_FIND_DATA data;
    if (!dash_fs_join(search, sizeof(search), dir, "*")) return false;
    HANDLE find = FindFirstFileA(search, &data);
    if (find == INVALID_HANDLE_VALUE)
    {
#if defined(NXDK) || defined(_WIN32)
        DWORD error = GetLastError();
        return (error == ERROR_FILE_NOT_FOUND || error == ERROR_NO_MORE_FILES) && dash_fs_is_dir(dir);
#else
        return errno == 0 && dash_fs_is_dir(dir);
#endif
    }

    bool complete = false;
    for (;;)
    {
        const char *name = data.cFileName;
        if (strcmp(name, ".") && strcmp(name, ".."))
        {
            if (!*name || strchr(name, '/') || strchr(name, '\\')) break;
            fs_entry_t *entry = malloc(sizeof(*entry) + strlen(name) + 1);
            if (!entry) break;
            strcpy(entry->name, name);
            entry->children = NULL;
            entry->next = *list;
            *list = entry;
        }
        if (!FindNextFileA(find, &data))
        {
#if defined(NXDK) || defined(_WIN32)
            complete = GetLastError() == ERROR_NO_MORE_FILES;
#else
            complete = errno == 0;
#endif
            break;
        }
    }
    return FindClose(find) && complete;
}

static bool snapshot(const char *path, fs_entry_t *entry)
{
    if (!read_stamp(path, &entry->stamp)) return false;
    if (!entry->stamp.directory) return true;
    if (!list_names(path, &entry->children)) return false;
    for (fs_entry_t *it = entry->children; it; it = it->next)
    {
        char child[DASH_MAX_PATH];
        if (!dash_fs_join(child, sizeof(child), path, it->name) || !snapshot(child, it))
            return false;
    }
    return true;
}

static bool remove_snapshot(const char *path, const fs_entry_t *entry)
{
    if (!unchanged(path, &entry->stamp)) return false;
    if (!entry->stamp.directory) return DeleteFileA(path) != 0;
    for (const fs_entry_t *it = entry->children; it; it = it->next)
    {
        char child[DASH_MAX_PATH];
        if (!dash_fs_join(child, sizeof(child), path, it->name) || !remove_snapshot(child, it))
            return false;
    }
    /* A new entry keeps its parent directory alive. */
    return RemoveDirectoryA(path) != 0;
}

bool dash_fs_delete(const char *path)
{
    if (dash_fs_protect_level(path) == DASH_FS_BLOCK) return false;
    fs_entry_t tree = {0};
    bool ok = snapshot(path, &tree) && remove_snapshot(path, &tree);
    free_entries(tree.children);
    return ok;
}

bool dash_fs_mkdir(const char *path)
{
    return path && *path && (dash_fs_exists(path) ? dash_fs_is_dir(path) : CreateDirectoryA(path, NULL) != 0);
}

static bool copy_snapshot(const char *src, const char *dst, const fs_entry_t *entry)
{
    if (!unchanged(src, &entry->stamp)) return false;
    if (!entry->stamp.directory)
    {
        file_stamp_t written;
        return CopyFileA(src, dst, TRUE) && read_stamp(dst, &written) &&
               !written.directory && written.size == entry->stamp.size && unchanged(src, &entry->stamp);
    }
    if (!CreateDirectoryA(dst, NULL)) return false;
    for (const fs_entry_t *it = entry->children; it; it = it->next)
    {
        char from[DASH_MAX_PATH], to[DASH_MAX_PATH];
        if (!dash_fs_join(from, sizeof(from), src, it->name) ||
            !dash_fs_join(to, sizeof(to), dst, it->name) ||
            !copy_snapshot(from, to, it)) return false;
    }
    return true;
}

/* Reserve a private sibling directory with an exclusive create. A failed
 * swap leaves the user's original in "old" if rollback is also impossible. */
static bool reserve_staging(const char *dst, char *dir, char *staged, char *backup)
{
    char parent[DASH_MAX_PATH];
    if (!dash_fs_parent(dst, parent, sizeof(parent))) return false;
    for (unsigned n = 0; n < 100; ++n)
    {
        char name[18];
        snprintf(name, sizeof(name), "hx-paste-%u", n);
        if (!dash_fs_join(dir, DASH_MAX_PATH, parent, name) ||
            !dash_fs_join(staged, DASH_MAX_PATH, dir, "new") ||
            !dash_fs_join(backup, DASH_MAX_PATH, dir, "old"))
            return false;
        if (!path_equal(dir, dst) && CreateDirectoryA(dir, NULL)) return true;
    }
    return false;
}

dash_transfer_result_t dash_fs_transfer(const char *src, const char *dst, bool move, bool replace,
                                        char *recovery)
{
    char dir[DASH_MAX_PATH], staged[DASH_MAX_PATH], backup[DASH_MAX_PATH];
    fs_entry_t tree = {0};
    dash_transfer_result_t result = DASH_TRANSFER_FAILED;
    recovery[0] = '\0';
    if (dash_fs_is_root(src) || dash_fs_is_drive_root(src) ||
        !dash_fs_disjoint(src, dst) || dash_fs_protect_level(dst) == DASH_FS_BLOCK ||
        (move && dash_fs_protect_level(src) == DASH_FS_BLOCK) ||
        dash_fs_exists(dst) != replace)
        return result;

    /* A direct rename needs neither a second copy nor a delete pass. */
    if (move && !replace
#ifdef NXDK
        && src[0] == dst[0]
#endif
        && MoveFileA(src, dst)) return DASH_TRANSFER_OK;

    if (!snapshot(src, &tree) || !reserve_staging(dst, dir, staged, backup))
        goto out;
    if (!copy_snapshot(src, staged, &tree)) goto cleanup;
    if (replace && !MoveFileA(dst, backup)) goto cleanup;
    if (!MoveFileA(staged, dst))
    {
        if (replace && !MoveFileA(backup, dst))
        {
            strcpy(recovery, backup);
            result = DASH_TRANSFER_RECOVER;
            goto out;
        }
        goto cleanup;
    }
    if (replace && !dash_fs_delete(backup))
    {
        strcpy(recovery, backup);
        result = DASH_TRANSFER_BACKUP;
        goto out;
    }
    result = move && !remove_snapshot(src, &tree) ? DASH_TRANSFER_SOURCE_REMAINS : DASH_TRANSFER_OK;
cleanup:
    if (dash_fs_exists(staged))
        dash_fs_delete(staged);
    RemoveDirectoryA(dir);
out:
    free_entries(tree.children);
    return result;
}

bool dash_fs_copy(const char *src, const char *dst)
{
    char recovery[DASH_MAX_PATH];
    return dash_fs_transfer(src, dst, false, false, recovery) == DASH_TRANSFER_OK;
}

bool dash_fs_move(const char *src, const char *dst)
{
    char recovery[DASH_MAX_PATH];
    return dash_fs_transfer(src, dst, true, false, recovery) == DASH_TRANSFER_OK;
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
