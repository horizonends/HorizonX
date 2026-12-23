// SPDX-License-Identifier: MIT
// Check for Updates: ask GitHub only when the Start menu entry is chosen.

#include "sodiumx.h"
#include "dash_update.h"
#include "dash_https.h"
#include "dash_fileops.h"

#include <SDL.h>
#include <bearssl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <time.h>

#ifndef SODIUMX_VERSION
#define SODIUMX_VERSION "2.4.0-modern"
#endif

#define UPDATE_API_URL "https://api.github.com/repos/horizonends/HorizonX/releases/latest"
#define UPDATE_JSON_MAX (1024 * 1024)
#define UPDATE_XBE_MAX (16 * 1024 * 1024)

typedef enum {
    UPDATE_IDLE = 0,
    UPDATE_CHECKING,
    UPDATE_READY,
    UPDATE_DOWNLOADING,
    UPDATE_FAILED,
    UPDATE_CURRENT
} update_phase_t;

static update_phase_t phase;
static char status_text[DASH_MAX_PATH + 96];
typedef struct {
    char tag[64];
    char url[512];
    char sha256[65];
    size_t size;
} release_t;
static release_t latest;
static size_t download_got;
static size_t download_total;
static lv_obj_t *status_label;
static lv_timer_t *status_timer;
static SDL_mutex *state_lock;
static SDL_atomic_t worker_running;

static void state_init(void)
{
    if (state_lock == NULL)
        state_lock = SDL_CreateMutex();
}

static void set_status(update_phase_t next, const char *text)
{
    state_init();
    SDL_LockMutex(state_lock);
    phase = next;
    strncpy(status_text, text, sizeof(status_text) - 1);
    status_text[sizeof(status_text) - 1] = '\0';
    SDL_UnlockMutex(state_lock);
}

static int parse_version(const char *text, int out[3])
{
    const char *p = text;
    int i;
    out[0] = out[1] = out[2] = 0;
    if (p == NULL)
        return 0;
    while (*p && !isdigit((unsigned char)*p))
        p++;
    if (!isdigit((unsigned char)*p))
        return 0;
    for (i = 0; i < 3; i++)
    {
        if (!isdigit((unsigned char)*p))
            break;
        out[i] = atoi(p);
        while (isdigit((unsigned char)*p))
            p++;
        if (*p == '.')
            p++;
        else
            break;
    }
    return 1;
}

static int version_cmp(const char *a, const char *b)
{
    int va[3], vb[3];
    int i;
    if (!parse_version(a, va) || !parse_version(b, vb))
        return 0;
    for (i = 0; i < 3; i++)
    {
        if (va[i] != vb[i])
            return va[i] - vb[i];
    }
    return 0;
}

static int asset_score(const char *name)
{
    size_t n = strlen(name);
    if (n < 4 || strcasecmp(name + n - 4, ".xbe") != 0)
        return 0;
    if (!SDL_strncasecmp(name, "HorizonX", 8)) return 3;
    if (!SDL_strncasecmp(name, "SodiumX", 7)) return 2;
    return !strcasecmp(name, "default.xbe");
}

/* Use the bundled SQLite JSON parser on a separate in-memory connection.
 * Every row belongs to one asset, including its size and optional digest. */
static bool parse_release(const char *json, release_t *release)
{
    static const char prefix[] = "https://github.com/horizonends/HorizonX/releases/download/";
    static const char sql[] =
        "SELECT json_extract(?1,'$.tag_name'), json_extract(a.value,'$.name'),"
        " json_extract(a.value,'$.browser_download_url'), json_extract(a.value,'$.size'),"
        " json_extract(a.value,'$.digest') FROM (SELECT 1)"
        " LEFT JOIN json_each(?1,'$.assets') AS a ON a.type='object'";
    sqlite3 *db = NULL;
    sqlite3_stmt *stmt = NULL;
    int best = 0, rc = SQLITE_ERROR;
    memset(release, 0, sizeof(*release));
    if (sqlite3_open(":memory:", &db) != SQLITE_OK ||
        sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK ||
        sqlite3_bind_text(stmt, 1, json, -1, SQLITE_STATIC) != SQLITE_OK)
        goto done;

    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW)
    {
        const char *tag = (const char *)sqlite3_column_text(stmt, 0);
        const char *name = (const char *)sqlite3_column_text(stmt, 1);
        const char *url = (const char *)sqlite3_column_text(stmt, 2);
        sqlite3_int64 bytes = sqlite3_column_int64(stmt, 3);
        const char *digest = (const char *)sqlite3_column_text(stmt, 4);
        if (!tag || !*tag || strlen(tag) >= sizeof(release->tag)) goto done;
        strcpy(release->tag, tag);
        if (!name || !url || strlen(url) >= sizeof(release->url) ||
            SDL_strncasecmp(url, prefix, sizeof(prefix) - 1) ||
            sqlite3_column_type(stmt, 3) != SQLITE_INTEGER || bytes < 4096 || bytes > UPDATE_XBE_MAX)
            continue;
        int score = asset_score(name);
        if (score <= best) continue;
        if (digest && (strncmp(digest, "sha256:", 7) || strlen(digest + 7) != 64))
            continue;
        strcpy(release->url, url);
        strcpy(release->sha256, digest ? digest + 7 : "");
        release->size = (size_t)bytes;
        best = score;
    }

done:
    sqlite3_finalize(stmt);
    sqlite3_close(db);
    return rc == SQLITE_DONE && release->tag[0];
}

static void progress_cb(size_t got, size_t total, void *user)
{
    (void)user;
    state_init();
    SDL_LockMutex(state_lock);
    download_got = got;
    download_total = total;
    SDL_UnlockMutex(state_lock);
}

static bool verify_xbe(const char *path, const release_t *release, size_t written)
{
    if (written != release->size || written < 4096 || written > UPDATE_XBE_MAX)
        return false;
    FILE *fp = fopen(path, "rb");
    if (!fp) return false;
    br_sha256_context hash;
    br_sha256_init(&hash);
    unsigned char data[4096], digest[32];
    size_t bytes = 0, n;
    bool valid = true;
    while ((n = fread(data, 1, sizeof(data), fp)) != 0)
    {
        if ((!bytes && (n < 4 || memcmp(data, "XBEH", 4))) || n > written - bytes)
        {
            valid = false;
            break;
        }
        br_sha256_update(&hash, data, n);
        bytes += n;
    }
    if (ferror(fp) || bytes != written) valid = false;
    if (fclose(fp) || !valid) return false;
    if (!release->sha256[0]) return true;
    br_sha256_out(&hash, digest);
    char hex[65];
    for (size_t i = 0; i < sizeof(digest); ++i)
        snprintf(hex + i * 2, 3, "%02x", (unsigned)digest[i]);
    return !strcasecmp(hex, release->sha256);
}

typedef struct {
    char running[DASH_MAX_PATH];
    char staging[DASH_MAX_PATH];
    char backup[DASH_MAX_PATH];
} update_paths_t;

/* Keep existing backups and incomplete downloads available for recovery. */
static bool update_paths(update_paths_t *paths)
{
    if (!dash_fs_running_path(paths->running, sizeof(paths->running))) return false;
    for (unsigned i = 0; i < 100; ++i)
    {
        char suffix[8] = "";
        if (i) snprintf(suffix, sizeof(suffix), ".%u", i);
        if (strlen(paths->running) + strlen(suffix) + sizeof(".update") > DASH_MAX_PATH ||
            strlen(dash_fs_basename(paths->running)) + strlen(suffix) + strlen(".update") > 42)
            return false;
        strcpy(paths->backup, paths->running);
        strcat(paths->backup, ".bak");
        strcat(paths->backup, suffix);
        strcpy(paths->staging, paths->running);
        strcat(paths->staging, ".update");
        strcat(paths->staging, suffix);
        if (!dash_fs_exists(paths->backup) && !dash_fs_exists(paths->staging)) return true;
    }
    return false;
}

/* Updater only. These are sibling renames of the running XBE. A failed
 * rename must never fall back to copying or recursively deleting files. */
static bool replace_running_dashboard(const update_paths_t *paths, const release_t *release,
                                      size_t written, char *err, size_t err_len)
{
    if (!verify_xbe(paths->staging, release, written))
    {
        snprintf(err, err_len, "The downloaded XBE failed verification.\nThe installed build is unchanged.");
        return false;
    }
    if (!MoveFileA(paths->running, paths->backup))
    {
        snprintf(err, err_len, "Could not back up the running dashboard.");
        return false;
    }
    if (!MoveFileA(paths->staging, paths->running))
    {
        if (MoveFileA(paths->backup, paths->running))
            snprintf(err, err_len, "Installation failed. The previous build was restored.");
        else
            snprintf(err, err_len, "Restore failed. Before rebooting, restore the backup at\n%s", paths->backup);
        return false;
    }
    return true;
}

static int SDLCALL check_thread(void *data)
{
    dash_https_response_t resp;
    char err[160];
    char msg[320];
    int cmp;

    (void)data;
    memset(&resp, 0, sizeof(resp));
    err[0] = '\0';

#ifdef NXDK
    {
        dash_net_info_t net;
        int waited = 0;
        dash_network_get_info(&net);
        if (!net.link_up)
        {
            set_status(UPDATE_FAILED, "Network is not connected.");
            SDL_AtomicSet(&worker_running, 0);
            return 0;
        }
        while (time(NULL) < 1704067200 && waited < 20)
        {
            SDL_Delay(500);
            waited++;
        }
    }
#endif

    if (!dash_https_get_mem(UPDATE_API_URL, UPDATE_JSON_MAX, &resp, err, sizeof(err)))
    {
        snprintf(msg, sizeof(msg), "Update check failed.\n%s", err[0] ? err : "Unknown error");
        set_status(UPDATE_FAILED, msg);
        SDL_AtomicSet(&worker_running, 0);
        return 0;
    }

    if (resp.status == 404)
    {
        dash_https_response_free(&resp);
        set_status(UPDATE_CURRENT, "No HorizonX release is published yet.");
        SDL_AtomicSet(&worker_running, 0);
        return 0;
    }
    if (resp.status != 200 || resp.body == NULL)
    {
        snprintf(msg, sizeof(msg), "GitHub returned HTTP %d.", resp.status);
        dash_https_response_free(&resp);
        set_status(UPDATE_FAILED, msg);
        SDL_AtomicSet(&worker_running, 0);
        return 0;
    }

    if (strlen(resp.body) != resp.body_len || !parse_release(resp.body, &latest))
    {
        dash_https_response_free(&resp);
        set_status(UPDATE_FAILED, "The latest release has no version tag.");
        SDL_AtomicSet(&worker_running, 0);
        return 0;
    }

    cmp = version_cmp(latest.tag, SODIUMX_VERSION);
    if (cmp <= 0)
    {
        snprintf(msg, sizeof(msg), "HorizonX is up to date.\nRunning %s.", SODIUMX_VERSION);
        dash_https_response_free(&resp);
        set_status(UPDATE_CURRENT, msg);
        SDL_AtomicSet(&worker_running, 0);
        return 0;
    }

    if (!latest.size)
    {
        dash_https_response_free(&resp);
        set_status(UPDATE_FAILED, "The release has no valid dashboard XBE and size.");
        SDL_AtomicSet(&worker_running, 0);
        return 0;
    }
    dash_https_response_free(&resp);

    snprintf(msg, sizeof(msg),
             "HorizonX %s is available.\nRunning %s.\nPress A to install.",
             latest.tag, SODIUMX_VERSION);
    set_status(UPDATE_READY, msg);
    SDL_AtomicSet(&worker_running, 0);
    return 0;
}

static int SDLCALL install_thread(void *data)
{
    (void)data;
#ifndef NXDK
    set_status(UPDATE_FAILED, "Install the Xbox build on the console.");
    SDL_AtomicSet(&worker_running, 0);
    return 0;
#endif
    update_paths_t paths;
    char err[DASH_MAX_PATH + 96] = "";
    size_t written = 0;
    if (!update_paths(&paths))
        set_status(UPDATE_FAILED, "Could not reserve update and backup names beside the dashboard.");
    else if (!dash_https_get_file(latest.url, paths.staging, latest.size, &written,
                                  progress_cb, NULL, err, sizeof(err)))
        set_status(UPDATE_FAILED, err[0] ? err : "Download failed. The installed build is unchanged.");
    else if (!replace_running_dashboard(&paths, &latest, written, err, sizeof(err)))
    {
        remove(paths.staging);
        set_status(UPDATE_FAILED, err);
    }
    else
    {
        set_status(UPDATE_CURRENT, "Install finished. Relaunching HorizonX...");
        lvgl_getlock();
        strcpy(dash_launch_path, paths.running);
        lv_set_quit(LV_QUIT_OTHER);
        lvgl_removelock();
    }
    SDL_AtomicSet(&worker_running, 0);
    return 0;
}

static void refresh_label(lv_timer_t *timer)
{
    char text[sizeof(status_text)];
    update_phase_t now;
    size_t got, total;

    (void)timer;
    if (status_label == NULL || !lv_obj_is_valid(status_label))
        return;

    SDL_LockMutex(state_lock);
    now = phase;
    strncpy(text, status_text, sizeof(text) - 1);
    text[sizeof(text) - 1] = '\0';
    got = download_got;
    total = download_total;
    SDL_UnlockMutex(state_lock);

    if (now == UPDATE_DOWNLOADING && got > 0)
    {
        if (total > 0)
            snprintf(text, sizeof(text), "Downloading the new HorizonX build...\n%u%%",
                     (unsigned)((got * 100) / total));
        else
            snprintf(text, sizeof(text), "Downloading the new HorizonX build...\n%u KB",
                     (unsigned)(got / 1024));
    }
    lv_label_set_text(status_label, text);
}

static void status_key(lv_event_t *event)
{
    lv_key_t key = *((lv_key_t *)lv_event_get_param(event));
    if (key != LV_KEY_ENTER) return;
    SDL_LockMutex(state_lock);
    bool ready = phase == UPDATE_READY;
    SDL_UnlockMutex(state_lock);
    if (!ready || !SDL_AtomicCAS(&worker_running, 0, 1)) return;

    set_status(UPDATE_DOWNLOADING, "Downloading the new HorizonX build...");
    SDL_Thread *thread = SDL_CreateThreadWithStackSize(install_thread, "hx_update_install", 128 * 1024, NULL);
    if (thread) SDL_DetachThread(thread);
    else
    {
        set_status(UPDATE_FAILED, "Could not start the installer.");
        SDL_AtomicSet(&worker_running, 0);
    }
}

static void status_deleted(lv_event_t *event)
{
    (void)event;
    status_label = NULL;
    if (status_timer)
    {
        lv_timer_del(status_timer);
        status_timer = NULL;
    }
}

void dash_update_open(void)
{
    lv_obj_t *window;
    SDL_Thread *thread;

    state_init();
    if (!state_lock || SDL_AtomicGet(&worker_running) || status_label)
        return;

    window = container_open();
    status_label = lv_label_create(window);
    lv_label_set_long_mode(status_label, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(status_label, 520);
    lv_obj_add_event_cb(status_label, status_key, LV_EVENT_KEY, NULL);
    lv_obj_add_event_cb(window, status_deleted, LV_EVENT_DELETE, NULL);
    lv_obj_add_flag(status_label, LV_OBJ_FLAG_CLICKABLE);

    download_got = 0;
    download_total = 0;
    memset(&latest, 0, sizeof(latest));
    set_status(UPDATE_CHECKING, "Checking GitHub for a newer HorizonX release...");
    lv_label_set_text(status_label, status_text);

    if (status_timer)
        lv_timer_del(status_timer);
    status_timer = lv_timer_create(refresh_label, 200, NULL);

    SDL_AtomicSet(&worker_running, 1);
    thread = SDL_CreateThreadWithStackSize(check_thread, "hx_update_check", 128 * 1024, NULL);
    if (thread == NULL)
    {
        SDL_AtomicSet(&worker_running, 0);
        set_status(UPDATE_FAILED, "Could not start the update check.");
        lv_label_set_text(status_label, status_text);
    }
    else
    {
        SDL_DetachThread(thread);
    }
}
