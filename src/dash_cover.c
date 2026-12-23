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
static char failed_ids[64][16];
static int failed_count;
static int network_failed;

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

static bool already_failed(const char *title_id)
{
    int i;
    for (i = 0; i < failed_count; i++)
    {
        if (strcmp(failed_ids[i], title_id) == 0)
            return true;
    }
    return false;
}

static void mark_failed(const char *title_id)
{
    if (failed_count >= 64 || already_failed(title_id))
        return;
    strncpy(failed_ids[failed_count], title_id, 15);
    failed_ids[failed_count][15] = '\0';
    failed_count++;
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
    const char *p = json;
    char first[16] = {0};

    if (json == NULL)
        return false;
    while ((p = strstr(p, "\"CoverID\"")) != NULL)
    {
        const char *colon = strchr(p, ':');
        const char *start;
        const char *end;
        const char *next;
        char id[16];
        size_t n = 0;

        if (colon == NULL)
            break;
        start = strchr(colon, '"');
        if (start == NULL)
            break;
        start++;
        end = strchr(start, '"');
        if (end == NULL)
            break;
        while (start < end && n + 1 < sizeof(id) && isdigit((unsigned char)*start))
            id[n++] = *start++;
        id[n] = '\0';
        next = strstr(end, "\"CoverID\"");
        if (id[0] && first[0] == '\0')
            strncpy(first, id, sizeof(first) - 1);
        if (id[0])
        {
            const char *official = strstr(end, "\"Official\"");
            if (official && (next == NULL || official < next) && strstr(official, "\"1\""))
            {
                strncpy(cover_id, id, cover_len - 1);
                cover_id[cover_len - 1] = '\0';
                return true;
            }
        }
        p = end;
    }
    if (first[0])
    {
        strncpy(cover_id, first, cover_len - 1);
        cover_id[cover_len - 1] = '\0';
        return true;
    }
    return false;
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
        network_failed = 1;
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
        if (!SDL_AtomicGet(&downloads_enabled) || network_failed || !network_ready() || already_failed(job.title_id))
            continue;
        /* Another page may already have downloaded the same cover. */
        if (!dash_cover_find_cached(job.launch_path, job.title_id, saved, sizeof(saved)) &&
            !download_cover(&job, saved, sizeof(saved)))
        {
            mark_failed(job.title_id);
            continue;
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
    network_failed = failed_count = 0;
}

void dash_cover_save(void)
{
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
