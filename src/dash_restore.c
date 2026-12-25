// SPDX-License-Identifier: MIT
// Stage an entire snapshot on the save volume. A disconnect must never
// truncate a live save, even when earlier files were received successfully.

#if !defined(NXDK) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include "dash_restore.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef NXDK
#include <windows.h>
#include <xboxkrnl/xboxkrnl.h>
int strcasecmp(const char *s1, const char *s2);
#define WORK_DIR "E:\\UDATA\\SodiumX\\restore"
#define SEP "\\"
#else
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <strings.h>
#define WORK_DIR "sodiumx_restore"
#define SEP "/"
#endif

/* Only an 'undo' journal permits changes to live saves. 'plan' means
 * receiving or finished, so only the private numbered files need cleanup. */
#define PLAN WORK_DIR SEP "plan"
#define UNDO WORK_DIR SEP "undo"
#define JOURNAL_MAGIC 0x52535401

typedef struct {
    uint32_t magic, count;
    char title_id[12];
} journal_t;

typedef struct {
    char path[RESTORE_PATH_SIZE];
    uint32_t existed, size, checksum;
} entry_t;

/* FNV-1a detects accidental journal damage and changes made to an installed
 * save while the dashboard was offline. Never roll those changes away. */
#define FNV_OFFSET 2166136261u

static uint32_t checksum(uint32_t hash, const void *buf, size_t len)
{
    const unsigned char *p = buf;
    for (size_t i = 0; i < len; ++i) hash = (hash ^ p[i]) * 16777619u;
    return hash;
}

static uint32_t journal_checksum(const journal_t *journal, const entry_t *entries)
{
    return checksum(checksum(FNV_OFFSET, journal, sizeof(*journal)), entries,
                    journal->count * sizeof(*entries));
}

typedef enum { MISSING, REGULAR, DIRECTORY, INVALID } path_type_t;

static path_type_t path_type(const char *path)
{
#ifdef NXDK
    DWORD attr = GetFileAttributesA(path);
    if (attr != INVALID_FILE_ATTRIBUTES)
        return (attr & FILE_ATTRIBUTE_DIRECTORY) ? DIRECTORY : REGULAR;
    DWORD error = GetLastError();
    return (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) ? MISSING : INVALID;
#else
    struct stat st;
    if (lstat(path, &st) != 0) return errno == ENOENT ? MISSING : INVALID;
    if (S_ISDIR(st.st_mode)) return DIRECTORY;
    return S_ISREG(st.st_mode) ? REGULAR : INVALID;
#endif
}

#ifdef NXDK
typedef HANDLE output_t;
#define BAD_OUTPUT INVALID_HANDLE_VALUE
#define make_dir(p) CreateDirectoryA(p, NULL)
#define remove_dir(p) RemoveDirectoryA(p)
#define move_file(a, b) MoveFileA(a, b)
#define delete_file(p) DeleteFileA(p)

static output_t create_file(const char *path)
{
    return CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
}

static bool write_all(output_t f, const void *buf, size_t len)
{
    DWORD written;
    return WriteFile(f, buf, len, &written, NULL) && written == len;
}

static bool flush_file(output_t f)
{
    IO_STATUS_BLOCK status;
    return NT_SUCCESS(NtFlushBuffersFile(f, &status));
}
#define close_file(f) CloseHandle(f)
#else
typedef int output_t;
#define BAD_OUTPUT (-1)
#define make_dir(p) (mkdir(p, 0700) == 0)
#define remove_dir(p) (rmdir(p) == 0)
#define delete_file(p) (unlink(p) == 0)
#define create_file(p) open(p, O_WRONLY | O_CREAT | O_EXCL, 0600)
#define flush_file(f) (fsync(f) == 0)
#define close_file(f) (close(f) == 0)

static bool move_file(const char *from, const char *to)
{
#ifdef __linux__
    return renameat2(AT_FDCWD, from, AT_FDCWD, to, RENAME_NOREPLACE) == 0;
#else
    return path_type(to) == MISSING && rename(from, to) == 0;
#endif
}

static bool write_all(output_t f, const void *buf, size_t len)
{
    return write(f, buf, len) == (ssize_t)len;
}
#endif

static bool valid_title(const char *id)
{
    if (strlen(id) != 8) return false;
    for (int i = 0; i < 8; ++i)
        if (!isxdigit((unsigned char)id[i])) return false;
    return true;
}

static bool destination(const char *rel, const char *title, char *out)
{
    const char *root;
    if (!strncmp(rel, "UDATA/", 6)) root = DASH_BACKUP_UDATA_PATH;
    else if (!strncmp(rel, "TDATA/", 6)) root = DASH_BACKUP_TDATA_PATH;
    else return false;

    if (strlen(rel) <= 15 || rel[14] != '/') return false;
    for (int i = 0; i < 8; ++i)
        if (tolower((unsigned char)rel[6 + i]) != tolower((unsigned char)title[i])) return false;

    const char *segment = rel + 15;
    for (const char *p = segment; ; ++p) {
        if (*p == '/' || !*p) {
            if (p == segment || (p - segment == 1 && *segment == '.') ||
                (p - segment == 2 && !strncmp(segment, "..", 2))) return false;
            if (!*p) break;
            segment = p + 1;
        } else if ((unsigned char)*p < 32 || *p == ':' || *p == '\\') return false;
    }
    int n = snprintf(out, RESTORE_PATH_SIZE, "%s" SEP "%s", root, rel + 6);
    if (n < 0 || n >= RESTORE_PATH_SIZE) return false;
#ifdef NXDK
    for (char *p = out; *p; ++p) if (*p == '/') *p = '\\';
#endif
    return true;
}

static bool ensure_parents(char *path)
{
    char *p = path;
#ifdef NXDK
    p += 3; /* E:\ */
#endif
    while ((p = strchr(p, SEP[0])) != NULL) {
        *p = '\0';
        path_type_t type = path_type(path);
        bool ok = type == DIRECTORY || (type == MISSING && make_dir(path));
        *p++ = SEP[0];
        if (!ok) return false;
    }
    return true;
}

static void file_names(uint32_t i, char *part, char *old)
{
    snprintf(part, RESTORE_PATH_SIZE, WORK_DIR SEP "%u.new", (unsigned)i);
    snprintf(old, RESTORE_PATH_SIZE, WORK_DIR SEP "%u.old", (unsigned)i);
}

static bool discard(const char *path)
{
    path_type_t type = path_type(path);
    return type == MISSING || (type == REGULAR && delete_file(path));
}

static bool cleanup(uint32_t count)
{
    char part[RESTORE_PATH_SIZE], old[RESTORE_PATH_SIZE];
    for (uint32_t i = 0; i < count; ++i) {
        file_names(i, part, old);
        if (!discard(part) || !discard(old)) return false;
    }
    return discard(PLAN) && remove_dir(WORK_DIR);
}

static bool validate_entry(const entry_t *entries, uint32_t i, const char *title, char *path)
{
    const entry_t *entry = &entries[i];
    if (!memchr(entry->path, '\0', sizeof(entry->path)) || entry->existed > 1 ||
        !destination(entry->path, title, path)) return false;
    for (uint32_t j = 0; j < i; ++j)
        if (!strcasecmp(entry->path, entries[j].path)) return false;
    return true;
}

static bool matches_replacement(const char *path, const entry_t *entry)
{
    if (path_type(path) != REGULAR) return false;
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    char buf[DASH_BACKUP_CHUNK_SIZE];
    uint32_t hash = FNV_OFFSET;
    uint32_t left = entry->size;
    while (left > 0) {
        size_t len = left < sizeof(buf) ? left : sizeof(buf);
        if (fread(buf, 1, len, f) != len) break;
        hash = checksum(hash, buf, len);
        left -= (uint32_t)len;
    }
    bool ok = !left && hash == entry->checksum && fgetc(f) == EOF && !ferror(f);
    return fclose(f) == 0 && ok;
}

/* A missing .new means it was installed. Move it back before putting the
 * original in place. Repeating this after a second interruption is safe. */
static bool rollback(const journal_t *journal, const entry_t *entries)
{
    char path[RESTORE_PATH_SIZE], part[RESTORE_PATH_SIZE], old[RESTORE_PATH_SIZE];
    bool ok = true;
    for (uint32_t i = journal->count; i-- > 0; ) {
        file_names(i, part, old);
        if (!destination(entries[i].path, journal->title_id, path) || !ensure_parents(path)) {
            ok = false;
            continue;
        }
        path_type_t backup = path_type(old);
        path_type_t staged = path_type(part);
        if (entries[i].existed && backup == MISSING) {
            /* Untouched, or this original has already been put back. */
            if (staged != REGULAR || path_type(path) != REGULAR) ok = false;
            continue;
        }
        if (backup != (entries[i].existed ? REGULAR : MISSING)) {
            ok = false;
            continue;
        }
        if (staged == MISSING && matches_replacement(path, &entries[i]) && move_file(path, part))
            staged = REGULAR;
        if (staged != REGULAR || (entries[i].existed && !move_file(old, path))) ok = false;
    }
    return ok && move_file(UNDO, PLAN);
}

bool dash_restore_recover(void)
{
    path_type_t dir = path_type(WORK_DIR);
    if (dir == MISSING) return true;
    if (dir != DIRECTORY) return false;

    path_type_t undo = path_type(UNDO), plan = path_type(PLAN);
    if (undo == MISSING && plan == MISSING) return remove_dir(WORK_DIR);
    if (!((undo == REGULAR && plan == MISSING) || (undo == MISSING && plan == REGULAR)))
        return false;

    FILE *f = fopen(undo == REGULAR ? UNDO : PLAN, "rb");
    if (!f) return false;
    journal_t journal;
    entry_t *entries = NULL;
    bool header = fread(&journal, sizeof(journal), 1, f) == 1;
    /* A stop between creating PLAN and writing its header predates all staging. */
    if (!header && plan == REGULAR && feof(f) && !ferror(f))
        return fclose(f) == 0 && discard(PLAN) && remove_dir(WORK_DIR);
    bool ok = header && journal.magic == JOURNAL_MAGIC && journal.count > 0 &&
              journal.count <= DASH_BACKUP_MAX_FILES && journal.title_id[8] == '\0' &&
              valid_title(journal.title_id);
    if (ok && undo == REGULAR) {
        uint32_t hash;
        entries = malloc(journal.count * sizeof(*entries));
        ok = entries && fread(entries, sizeof(*entries), journal.count, f) == journal.count &&
             fread(&hash, sizeof(hash), 1, f) == 1 && hash == journal_checksum(&journal, entries) &&
             fgetc(f) == EOF && !ferror(f);
        char path[RESTORE_PATH_SIZE];
        for (uint32_t i = 0; ok && i < journal.count; ++i)
            ok = validate_entry(entries, i, journal.title_id, path);
    }
    if (fclose(f) != 0) ok = false;
    if (ok && undo == REGULAR) ok = rollback(&journal, entries);
    free(entries);
    return ok && cleanup(journal.count);
}

static bool parse_number(const char *s, uint32_t limit, uint32_t *out)
{
    if (!*s) return false;
    uint32_t value = 0;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9') return false;
        uint32_t digit = (uint32_t)(*s - '0');
        if (value > (limit - digit) / 10) return false;
        value = value * 10 + digit;
    }
    *out = value;
    return true;
}

static _Atomic bool stopping;

void dash_restore_stop(void)
{
    stopping = true;
}

/* Fail after 15 seconds of inactivity. Check for shutdown between waits so
 * quitting during a stalled transfer does not hold up a game launch. */
static ssize_t receive(BK_SOCKET_TYPE fd, void *buf, size_t size)
{
    struct pollfd p = { .fd = fd, .events = POLLIN };
    for (int i = 0; i < 60 && !stopping; ++i) {
        int ready = poll(&p, 1, 250);
        if (ready < 0) break;
        if (ready > 0) return bk_recv(fd, buf, size);
    }
    return -1;
}

int dash_backup_recv_line(BK_SOCKET_TYPE fd, char *buf, int max)
{
    for (int i = 0; i < max; ++i) {
        if (receive(fd, buf + i, 1) != 1 || buf[i] == '\0') return -1;
        if (buf[i] == '\n') {
            buf[i] = '\0';
            return i;
        }
    }
    return -1;
}

static bool receive_file(BK_SOCKET_TYPE fd, const char *part, entry_t *entry)
{
    output_t f = create_file(part);
    if (f == BAD_OUTPUT) return false;
    char buf[DASH_BACKUP_CHUNK_SIZE];
    bool ok = true;
    uint32_t size = entry->size;
    entry->checksum = FNV_OFFSET;
    while (size > 0) {
        ssize_t n = receive(fd, buf, size < sizeof(buf) ? size : sizeof(buf));
        if (n <= 0 || !write_all(f, buf, (size_t)n)) {
            ok = false;
            break;
        }
        entry->checksum = checksum(entry->checksum, buf, (size_t)n);
        size -= (uint32_t)n;
    }
    ok = ok && flush_file(f);
    return close_file(f) && ok;
}

static bool stage_files(BK_SOCKET_TYPE fd, const journal_t *journal, entry_t *entries,
                        char *failed_path)
{
    char line[512], path[RESTORE_PATH_SIZE], part[RESTORE_PATH_SIZE], old[RESTORE_PATH_SIZE];
    for (uint32_t i = 0; i < journal->count; ++i) {
        failed_path[0] = '\0';
        if (dash_backup_recv_line(fd, line, sizeof(line)) < 0 || strncmp(line, "RFILE ", 6))
            return false;
        char *rel = line + 6;
        char *tab = strchr(rel, '\t');
        if (!tab || !parse_number(tab + 1, UINT32_MAX, &entries[i].size)) return false;
        *tab = '\0';
        if (strlen(rel) >= sizeof(entries[i].path)) return false;
        for (char *p = rel; *p; ++p) if (*p == '\\') *p = '/';
        strcpy(entries[i].path, rel);
        if (!validate_entry(entries, i, journal->title_id, path)) return false;
        strcpy(failed_path, rel);
        file_names(i, part, old);
        if (!receive_file(fd, part, &entries[i])) return false;
    }
    failed_path[0] = '\0';
    if (dash_backup_recv_line(fd, line, sizeof(line)) < 0 || strcmp(line, "RESTORE_DONE"))
        return false;

    /* No live paths are created until the final marker has arrived. */
    for (uint32_t i = 0; i < journal->count; ++i) {
        strcpy(failed_path, entries[i].path);
        if (!destination(entries[i].path, journal->title_id, path) || !ensure_parents(path))
            return false;
        path_type_t type = path_type(path);
        if (type != MISSING && type != REGULAR) return false;
        entries[i].existed = type == REGULAR;
    }
    failed_path[0] = '\0';
    return true;
}

static restore_result_t install(const journal_t *journal, const entry_t *entries, char *failed_path)
{
    if (!move_file(PLAN, UNDO)) return RESTORE_FAILED;
    char path[RESTORE_PATH_SIZE], part[RESTORE_PATH_SIZE], old[RESTORE_PATH_SIZE];
    for (uint32_t i = 0; i < journal->count; ++i) {
        strcpy(failed_path, entries[i].path);
        file_names(i, part, old);
        if (!destination(entries[i].path, journal->title_id, path) ||
            (entries[i].existed && !move_file(path, old)) || !move_file(part, path))
            goto failed;
    }
    failed_path[0] = '\0';
    if (move_file(UNDO, PLAN)) return RESTORE_OK;

failed:
    return rollback(journal, entries) ? RESTORE_FAILED : RESTORE_RECOVERY_NEEDED;
}

restore_result_t dash_restore_receive(BK_SOCKET_TYPE fd, const char *title_id,
                                      char failed_path[RESTORE_PATH_SIZE])
{
    failed_path[0] = '\0';
    if (!dash_restore_recover()) return RESTORE_RECOVERY_NEEDED;

    journal_t journal = { .magic = JOURNAL_MAGIC };
    char line[512];
    if (!valid_title(title_id) || dash_backup_recv_line(fd, line, sizeof(line)) < 0 ||
        strncmp(line, "RESTORE_BEGIN ", 14) ||
        !parse_number(line + 14, DASH_BACKUP_MAX_FILES, &journal.count) || !journal.count)
        return RESTORE_FAILED;
    strcpy(journal.title_id, title_id);

    entry_t *entries = calloc(journal.count, sizeof(*entries));
    if (!entries || !make_dir(WORK_DIR)) {
        free(entries);
        return RESTORE_FAILED;
    }
    restore_result_t result = RESTORE_FAILED;
    output_t f = create_file(PLAN);
    if (f != BAD_OUTPUT) {
        bool ok = write_all(f, &journal, sizeof(journal)) && flush_file(f) &&
                  stage_files(fd, &journal, entries, failed_path);
        if (ok) {
            uint32_t hash = journal_checksum(&journal, entries);
            ok = write_all(f, entries, journal.count * sizeof(*entries)) &&
                 write_all(f, &hash, sizeof(hash)) && flush_file(f);
        }
        if (close_file(f) && ok && !stopping) result = install(&journal, entries, failed_path);
    }
    free(entries);
    /* Never discard originals if rollback needs to be retried at startup.
     * A failed cleanup leaves PLAN for the next startup or restore. */
    if (result != RESTORE_RECOVERY_NEEDED) cleanup(journal.count);
    return result;
}
