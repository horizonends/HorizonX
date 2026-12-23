#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "dash_linux.h"

// Initialize the critical section
void InitializeCriticalSection(CRITICAL_SECTION *cs)
{
    pthread_mutex_init(&cs->mutex, NULL);
}

// Enter the critical section
void EnterCriticalSection(CRITICAL_SECTION *cs)
{
    pthread_mutex_lock(&cs->mutex);
}

// Leave the critical section
void LeaveCriticalSection(CRITICAL_SECTION *cs)
{
    pthread_mutex_unlock(&cs->mutex);
}

static char *convert_path(const char *path)
{
    char *result = strdup(path);
    for (char *p = result; p && *p; ++p)
        if (*p == '\\') *p = '/';
    return result;
}

int FindNextFileA(void *hFindFile, WIN32_FIND_DATA *findData)
{
    DIR *dir = hFindFile;
    errno = 0;
    struct dirent *entry = readdir(dir);
    if (!entry) return 0; /* errno distinguishes end-of-list from a failed read. */
    struct stat st;
    if (fstatat(dirfd(dir), entry->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0)
        return 0;
    if (strlen(entry->d_name) >= sizeof(findData->cFileName) || strchr(entry->d_name, '\\'))
    {
        errno = EINVAL;
        return 0;
    }
    strcpy(findData->cFileName, entry->d_name);
    findData->dwFileAttributes = S_ISDIR(st.st_mode) ? FILE_ATTRIBUTE_DIRECTORY : 0;
    return 1;
}

void *FindFirstFileA(const char *path, WIN32_FIND_DATA *findData)
{
    char *name = convert_path(path);
    if (!name) return INVALID_HANDLE_VALUE;
    size_t n = strlen(name);
    if (n >= 2 && !strcmp(name + n - 2, "/*"))
        name[n - 2] = '\0';
    DIR *dir = opendir(name);
    free(name);
    if (!dir) return INVALID_HANDLE_VALUE;
    if (FindNextFileA(dir, findData)) return dir;
    int error = errno;
    closedir(dir);
    errno = error;
    return INVALID_HANDLE_VALUE;
}

int FindClose(void *hFindFile)
{
    return closedir(hFindFile) == 0;
}

unsigned long GetFileAttributes(const char *path)
{
    struct stat statbuf;
    char *_path = convert_path(path);
    if (_path && lstat(_path, &statbuf) == 0)
    {
        free(_path);
        if (S_ISDIR(statbuf.st_mode))
        {
            return FILE_ATTRIBUTE_DIRECTORY;
        }
        else
        {
            return 0;
        }
    }
    free(_path);
    return INVALID_FILE_ATTRIBUTES;
}

int CopyFileA(const char *existing, const char *new_path, int fail_if_exists)
{
    char *src = convert_path(existing);
    char *dst = convert_path(new_path);
    FILE *in;
    FILE *out;
    char buf[64 * 1024];
    size_t n;
    int ok = 0;

    if (!src || !dst)
    {
        free(src);
        free(dst);
        return 0;
    }

    in = fopen(src, "rb");
    if (in == NULL)
    {
        free(src);
        free(dst);
        return 0;
    }
    out = fopen(dst, fail_if_exists ? "wbx" : "wb");
    if (out == NULL)
    {
        fclose(in);
        free(src);
        free(dst);
        return 0;
    }

    ok = 1;
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0)
    {
        if (fwrite(buf, 1, n, out) != n)
        {
            ok = 0;
            break;
        }
    }
    if (ferror(in))
        ok = 0;

    if (fclose(in) != 0) ok = 0;
    if (fclose(out) != 0) ok = 0;
    free(src);
    free(dst);
    return ok;
}

int MoveFileA(const char *existing, const char *new_path)
{
    char *src = convert_path(existing);
    char *dst = convert_path(new_path);
    int rc = -1;
    if (src && dst)
    {
#ifdef __linux__
        rc = renameat2(AT_FDCWD, src, AT_FDCWD, dst, RENAME_NOREPLACE);
#else
        struct stat st;
        if (lstat(dst, &st) != 0 && errno == ENOENT)
            rc = rename(src, dst);
#endif
    }
    free(src);
    free(dst);
    return rc == 0;
}

int DeleteFileA(const char *path)
{
    char *p = convert_path(path);
    int rc = p ? unlink(p) : -1;
    free(p);
    return rc == 0;
}

int CreateDirectoryA(const char *path, void *security)
{
    char *p = convert_path(path);
    int rc;
    (void)security;
    rc = p ? mkdir(p, 0755) : -1;
    free(p);
    return rc == 0;
}

int RemoveDirectoryA(const char *path)
{
    char *p = convert_path(path);
    int rc = p ? rmdir(p) : -1;
    free(p);
    return rc == 0;
}
