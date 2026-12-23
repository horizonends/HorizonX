// SPDX-License-Identifier: MIT
// Fetch missing covers in the background. A failed download leaves the
// default thumbnail in place and does not block the library.

#include "sodiumx.h"
#include "dash_cover.h"
#include "dash_https.h"
#include "dash_scroller.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#ifdef NXDK
#include <windows.h>
#else
#include <sys/stat.h>
#endif

#define COVER_QUEUE_MAX 128
#define COVER_INFO_MAX (32 * 1024)
#define COVER_IMAGE_MAX (512 * 1024)

typedef struct {
    uint32_t request;
    char launch_path[DASH_MAX_PATH];
    char title_id[16];
} cover_job_t;

static bool cover_enabled = true;
static cover_job_t cover_queue[COVER_QUEUE_MAX];
static int cover_head;
static int cover_tail;
static int cover_count;
static SDL_mutex *cover_mutex;
static SDL_Thread *cover_thread;
static SDL_atomic_t cover_running;
static SDL_atomic_t downloads_enabled;
/* Only the worker accesses the retry table. A transient failure must not
 * disable unrelated covers or suppress a title for the whole session. */
#define COVER_RETRY_MS 30000u
static struct {
    char title_id[9];
    Uint32 when;
} failures[64];
static unsigned next_failure;
static SDL_atomic_t reset_failures;

static const char *data_root(void)
{
#ifdef NXDK
    return "E:\\UDATA\\SodiumX";
#else
    return ".";
#endif
}

static void ensure_dir(const char *path)
{
#ifdef NXDK
    CreateDirectoryA(path, NULL);
#else
    mkdir(path, 0755);
#endif
}

static bool file_exists(const char *path)
{
    FILE *fp = fopen(path, "rb");
    if (fp == NULL)
        return false;
    fclose(fp);
    return true;
}

static bool jpeg_file_ok(const char *path)
{
    unsigned char magic[2];
    FILE *fp = fopen(path, "rb");
    if (fp == NULL)
        return false;
    if (fread(magic, 1, 2, fp) != 2 || magic[0] != 0xFF || magic[1] != 0xD8)
    {
        fclose(fp);
        return false;
    }
    fclose(fp);
    return true;
}

static void cache_path_for(const char *title_id, char *out, size_t out_len)
{
    char dir[DASH_MAX_PATH];
    lv_snprintf(dir, sizeof(dir), "%s%ccovers", data_root(), DASH_PATH_SEPARATOR);
    ensure_dir(data_root());
    ensure_dir(dir);
    lv_snprintf(out, out_len, "%s%c%s.tbn", dir, DASH_PATH_SEPARATOR, title_id);
}

static void local_thumb_path(const char *launch_path, char *out, size_t out_len)
{
    const char *sep;
    size_t dir_len;

    out[0] = '\0';
    if (launch_path == NULL)
        return;
    sep = strrchr(launch_path, DASH_PATH_SEPARATOR);
    if (sep == NULL)
        return;
    dir_len = (size_t)(sep - launch_path + 1);
    if (dir_len + strlen(DASH_GAME_THUMBNAIL) + 1 > out_len)
        return;
    memcpy(out, launch_path, dir_len);
    strcpy(out + dir_len, DASH_GAME_THUMBNAIL);
}

static bool title_id_ok(const char *title_id)
{
    size_t i;
    if (title_id == NULL || strlen(title_id) != 8)
        return false;
    if (strcmp(title_id, "00000000") == 0)
        return false;
    for (i = 0; i < 8; i++)
    {
        if (!isxdigit((unsigned char)title_id[i]))
            return false;
    }
    return true;
}

static void upper_id(char *dst, const char *src)
{
    size_t i;
    for (i = 0; i < 8 && src[i]; i++)
        dst[i] = (char)toupper((unsigned char)src[i]);
    dst[i] = '\0';
}

static bool retry_later(const char *title_id)
{
    Uint32 now = SDL_GetTicks();
    for (unsigned i = 0; i < DASH_ARRAY_SIZE(failures); ++i)
        if (!strcmp(failures[i].title_id, title_id) &&
            now - failures[i].when < COVER_RETRY_MS)
            return true;
    return false;
}

static void mark_failed(const char *title_id)
{
    memcpy(failures[next_failure].title_id, title_id, 9);
    failures[next_failure].when = SDL_GetTicks();
    next_failure = (next_failure + 1) % DASH_ARRAY_SIZE(failures);
}

static bool network_ready(void)
{
#ifdef NXDK
    dash_net_info_t info;
    memset(&info, 0, sizeof(info));
    dash_network_get_info(&info);
    return info.link_up;
#else
    return true;
#endif
}

static int cover_pref_cb(void *param, int argc, char **argv, char **azColName)
{
    (void)azColName;
    if (argc > 0 && argv && argv[0] && param)
        *(bool *)param = strcmp(argv[0], "0") != 0;
    return 0;
}

static bool parse_cover_id(const char *json, char *cover_id, size_t cover_len)
{
    /* Use the same SQLite JSON support as the updater. Match the flag
     * and ID in one object even if Official appears before CoverID. */
    static const char query[] =
        "SELECT json_extract(value,'$.CoverID'),json_extract(value,'$.Official')"
        " FROM json_tree(?1) WHERE type='object'";
    sqlite3 *db = NULL;
    sqlite3_stmt *stmt = NULL;
    int rc = SQLITE_ERROR;
    bool official = false;
    if (!json || !cover_id || !cover_len) return false;
    cover_id[0] = '\0';
    if (sqlite3_open(":memory:", &db) != SQLITE_OK ||
        sqlite3_prepare_v2(db, query, -1, &stmt, NULL) != SQLITE_OK ||
        sqlite3_bind_text(stmt, 1, json, -1, SQLITE_STATIC) != SQLITE_OK)
        goto done;

    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW)
    {
        const char *id = (const char *)sqlite3_column_text(stmt, 0);
        const char *flag = (const char *)sqlite3_column_text(stmt, 1);
        size_t n = sqlite3_column_bytes(stmt, 0);
        if (!id || !n || n >= cover_len || strspn(id, "0123456789") != n)
            continue;
        bool preferred = flag && sqlite3_column_bytes(stmt, 1) == 1 && flag[0] == '1';
        if (!cover_id[0] || (preferred && !official))
        {
            memcpy(cover_id, id, n + 1);
            official = preferred;
        }
    }
done:
    sqlite3_finalize(stmt);
    sqlite3_close(db);
    return rc == SQLITE_DONE && cover_id[0];
}

static bool copy_file(const char *src, const char *dst)
{
    FILE *in = fopen(src, "rb");
    FILE *out;
    char buf[1024];
    size_t n;
    int ok = 1;

    if (in == NULL)
        return false;
    out = fopen(dst, "wb");
    if (out == NULL)
    {
        fclose(in);
        return false;
    }
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0)
    {
        if (fwrite(buf, 1, n, out) != n)
        {
            ok = 0;
            break;
        }
    }
    fclose(in);
    fclose(out);
    return ok && jpeg_file_ok(dst);
}

static bool download_cover(const cover_job_t *job, char *saved, size_t saved_len)
{
    char url[192];
    char err[96];
    char cover_id[16];
    char cache[DASH_MAX_PATH];
    char local[DASH_MAX_PATH];
    dash_https_response_t info;
    size_t written = 0;

    memset(&info, 0, sizeof(info));
    lv_snprintf(url, sizeof(url),
                "https://xboxunity.net/Resources/Lib/CoverInfo.php?titleid=%s",
                job->title_id);
    if (!dash_https_get_mem(url, COVER_INFO_MAX, &info, err, sizeof(err)))
    {
        dash_https_response_free(&info);
        return false;
    }
    if (info.status != 200)
    {
        dash_https_response_free(&info);
        return false;
    }
    if (!parse_cover_id(info.body, cover_id, sizeof(cover_id)))
    {
        dash_https_response_free(&info);
        return false;
    }
    dash_https_response_free(&info);

    if (!SDL_AtomicGet(&downloads_enabled) || !network_ready()) return false;
    cache_path_for(job->title_id, cache, sizeof(cache));
    lv_snprintf(url, sizeof(url),
                "https://assets.xboxunity.net/web/Covers/%s/%s/Thumb.jpg",
                job->title_id, cover_id);
    if (!dash_https_get_file(url, cache, COVER_IMAGE_MAX, &written, NULL, NULL, err, sizeof(err)) ||
        written < 128 || !jpeg_file_ok(cache))
    {
        remove(cache);
        return false;
    }

    local_thumb_path(job->launch_path, local, sizeof(local));
    if (local[0] && copy_file(cache, local))
    {
        strncpy(saved, local, saved_len - 1);
        saved[saved_len - 1] = '\0';
        return true;
    }

    strncpy(saved, cache, saved_len - 1);
    saved[saved_len - 1] = '\0';
    return true;
}

static int cover_worker(void *param)
{
    (void)param;
    while (SDL_AtomicGet(&cover_running))
    {
        cover_job_t job;
        char saved[DASH_MAX_PATH];
        int have = 0;

        SDL_LockMutex(cover_mutex);
        if (cover_count > 0)
        {
            job = cover_queue[cover_head];
            cover_head = (cover_head + 1) % COVER_QUEUE_MAX;
            cover_count--;
            have = 1;
        }
        SDL_UnlockMutex(cover_mutex);

        if (!have)
        {
            SDL_Delay(50);
            continue;
        }
        if (SDL_AtomicSet(&reset_failures, 0)) memset(failures, 0, sizeof(failures));
        if (!SDL_AtomicGet(&downloads_enabled) || !network_ready()) continue;
        /* Another page may already have downloaded the same cover. */
        if (!dash_cover_find_cached(job.launch_path, job.title_id, saved, sizeof(saved)))
        {
            if (retry_later(job.title_id)) continue;
            if (!download_cover(&job, saved, sizeof(saved)))
            {
                mark_failed(job.title_id);
                continue;
            }
        }
        if (SDL_AtomicGet(&cover_running) && SDL_AtomicGet(&downloads_enabled))
            dash_scroller_apply_thumbnail(job.request, saved);
    }
    return 0;
}

void dash_cover_init(void)
{
    db_command_with_callback(
        "CREATE TABLE IF NOT EXISTS horizonx_prefs (key TEXT PRIMARY KEY, value TEXT)",
        NULL, NULL);
    cover_enabled = 1;
    db_command_with_callback("SELECT value FROM horizonx_prefs WHERE key = \"cover_download\"",
                             cover_pref_cb, &cover_enabled);
    cover_mutex = SDL_CreateMutex();
    if (!cover_mutex) return;
    SDL_AtomicSet(&downloads_enabled, cover_enabled);
    SDL_AtomicSet(&cover_running, 1);
    cover_thread = SDL_CreateThread(cover_worker, "cover_thread", NULL);
    if (!cover_thread) dash_cover_shutdown();
}

void dash_cover_shutdown(void)
{
    SDL_AtomicSet(&cover_running, 0);
    if (cover_thread) SDL_WaitThread(cover_thread, NULL);
    cover_thread = NULL;
    if (cover_mutex) SDL_DestroyMutex(cover_mutex);
    cover_mutex = NULL;
    cover_head = cover_tail = cover_count = 0;
    memset(failures, 0, sizeof(failures));
    next_failure = 0;
}

void dash_cover_save(void)
{
    if (!cover_enabled) SDL_AtomicSet(&reset_failures, 1);
    SDL_AtomicSet(&downloads_enabled, cover_enabled);
    char cmd[SQL_MAX_COMMAND_LEN];
    lv_snprintf(cmd, sizeof(cmd),
                "INSERT OR REPLACE INTO horizonx_prefs (key, value) VALUES (\"cover_download\", \"%u\")",
                (unsigned)(cover_enabled ? 1 : 0));
    db_command_with_callback(cmd, NULL, NULL);
}

bool *dash_cover_enabled_ptr(void)
{
    return &cover_enabled;
}

bool dash_cover_find_cached(const char *launch_path, const char *title_id, char *out, unsigned out_len)
{
    char local[DASH_MAX_PATH];
    char cache[DASH_MAX_PATH];
    char id[16];

    if (out == NULL || out_len == 0)
        return false;
    out[0] = '\0';
    local_thumb_path(launch_path, local, sizeof(local));
    if (local[0] && file_exists(local))
    {
        strncpy(out, local, out_len - 1);
        out[out_len - 1] = '\0';
        return true;
    }
    if (!title_id_ok(title_id))
        return false;
    upper_id(id, title_id);
    cache_path_for(id, cache, sizeof(cache));
    if (file_exists(cache) && jpeg_file_ok(cache))
    {
        strncpy(out, cache, out_len - 1);
        out[out_len - 1] = '\0';
        return true;
    }
    return false;
}

void dash_cover_request(uint32_t request, const char *launch_path, const char *title_id)
{
    char id[16];

    if (!cover_enabled || launch_path == NULL || !title_id_ok(title_id))
        return;
    if (!network_ready() || cover_mutex == NULL)
        return;
    upper_id(id, title_id);

    SDL_LockMutex(cover_mutex);
    if (cover_count < COVER_QUEUE_MAX)
    {
        cover_job_t *job = &cover_queue[cover_tail];
        job->request = request;
        strncpy(job->launch_path, launch_path, sizeof(job->launch_path) - 1);
        job->launch_path[sizeof(job->launch_path) - 1] = '\0';
        strncpy(job->title_id, id, sizeof(job->title_id) - 1);
        job->title_id[sizeof(job->title_id) - 1] = '\0';
        cover_tail = (cover_tail + 1) % COVER_QUEUE_MAX;
        cover_count++;
    }
    SDL_UnlockMutex(cover_mutex);
}
