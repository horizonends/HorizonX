// SPDX-License-Identifier: MIT
// Check for Updates: ask GitHub only when the Start menu entry is chosen.

#include "sodiumx.h"
#include "dash_update.h"
#include "dash_https.h"
#include "dash_fileops.h"

#include <SDL.h>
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
static char status_text[320];
static char latest_tag[64];
static char asset_url[512];
static size_t download_got;
static size_t download_total;
static lv_obj_t *status_label;
static lv_timer_t *status_timer;
static SDL_mutex *state_lock;
static int worker_running;
static int install_requested;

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

static const char *json_string_after(const char *json, const char *key, char *out, size_t out_len)
{
    const char *p = strstr(json, key);
    size_t n = 0;
    if (p == NULL)
        return NULL;
    p = strchr(p + strlen(key), ':');
    if (p == NULL)
        return NULL;
    p++;
    while (*p == ' ' || *p == '\t')
        p++;
    if (*p != '"')
        return NULL;
    p++;
    while (*p && *p != '"' && n + 1 < out_len)
    {
        if (*p == '\\' && p[1])
            p++;
        out[n++] = *p++;
    }
    out[n] = '\0';
    return out;
}

static int asset_score(const char *name)
{
    size_t n = strlen(name);
    if (n < 4 || strcasecmp(name + n - 4, ".xbe") != 0)
        return 0;
    if (strstr(name, "HorizonX") || strstr(name, "horizonx"))
        return 3;
    if (strcasecmp(name, "default.xbe") == 0)
        return 2;
    return 1;
}

static int find_xbe_asset(const char *json, char *url, size_t url_len)
{
    const char *p = json;
    int best = 0;
    url[0] = '\0';
    while ((p = strstr(p, "\"name\"")) != NULL)
    {
        char name[160];
        char found[512];
        const char *window_end;
        int score;
        if (json_string_after(p, "\"name\"", name, sizeof(name)) == NULL)
            break;
        score = asset_score(name);
        window_end = strstr(p + 6, "\"name\"");
        if (score > best)
        {
            const char *u = strstr(p, "\"browser_download_url\"");
            if (u && (window_end == NULL || u < window_end) &&
                json_string_after(u, "\"browser_download_url\"", found, sizeof(found)))
            {
                strncpy(url, found, url_len - 1);
                url[url_len - 1] = '\0';
                best = score;
            }
        }
        p += 6;
    }
    return best > 0;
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

#ifdef NXDK
static int file_looks_like_xbe(const char *path)
{
    FILE *fp = fopen(path, "rb");
    char magic[4];
    if (fp == NULL)
        return 0;
    if (fread(magic, 1, 4, fp) != 4)
    {
        fclose(fp);
        return 0;
    }
    fclose(fp);
    return memcmp(magic, "XBEH", 4) == 0;
}

static int replace_running_dashboard(const char *staging, char *err, size_t err_len)
{
    char running[DASH_MAX_PATH];
    char backup[DASH_MAX_PATH];

    if (!dash_fs_running_path(running, sizeof(running)))
    {
        snprintf(err, err_len, "Could not find the running dashboard");
        return 0;
    }
    if (strlen(running) + 5 >= sizeof(backup))
    {
        snprintf(err, err_len, "Dashboard path is too long");
        return 0;
    }
    snprintf(backup, sizeof(backup), "%s.bak", running);
    remove(backup);

    if (!dash_fs_move(running, backup))
    {
        snprintf(err, err_len, "Could not move the current dashboard aside");
        return 0;
    }
    if (!dash_fs_move(staging, running))
    {
        dash_fs_move(backup, running);
        snprintf(err, err_len, "Could not install the new dashboard");
        return 0;
    }
    remove(backup);
    strncpy(dash_launch_path, running, DASH_MAX_PATH - 1);
    dash_launch_path[DASH_MAX_PATH - 1] = '\0';
    return 1;
}

#endif

static int SDLCALL check_thread(void *data)
{
    dash_https_response_t resp;
    char err[160];
    char tag[64];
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
            worker_running = 0;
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
        worker_running = 0;
        return 0;
    }

    if (resp.status == 404)
    {
        dash_https_response_free(&resp);
        set_status(UPDATE_CURRENT, "No HorizonX release is published yet.");
        worker_running = 0;
        return 0;
    }
    if (resp.status != 200 || resp.body == NULL)
    {
        snprintf(msg, sizeof(msg), "GitHub returned HTTP %d.", resp.status);
        dash_https_response_free(&resp);
        set_status(UPDATE_FAILED, msg);
        worker_running = 0;
        return 0;
    }

    if (json_string_after(resp.body, "\"tag_name\"", tag, sizeof(tag)) == NULL)
    {
        dash_https_response_free(&resp);
        set_status(UPDATE_FAILED, "The latest release has no version tag.");
        worker_running = 0;
        return 0;
    }

    cmp = version_cmp(tag, SODIUMX_VERSION);
    if (cmp <= 0)
    {
        snprintf(msg, sizeof(msg), "HorizonX is up to date.\nRunning %s.", SODIUMX_VERSION);
        dash_https_response_free(&resp);
        set_status(UPDATE_CURRENT, msg);
        worker_running = 0;
        return 0;
    }

    if (!find_xbe_asset(resp.body, asset_url, sizeof(asset_url)))
    {
        dash_https_response_free(&resp);
        set_status(UPDATE_FAILED, "The newer release has no dashboard XBE.");
        worker_running = 0;
        return 0;
    }
    dash_https_response_free(&resp);

    SDL_LockMutex(state_lock);
    strncpy(latest_tag, tag, sizeof(latest_tag) - 1);
    latest_tag[sizeof(latest_tag) - 1] = '\0';
    SDL_UnlockMutex(state_lock);

    snprintf(msg, sizeof(msg),
             "HorizonX %s is available.\nRunning %s.\nPress A to install.",
             tag, SODIUMX_VERSION);
    set_status(UPDATE_READY, msg);
    worker_running = 0;
    return 0;
}

static int SDLCALL install_thread(void *data)
{
    char running[DASH_MAX_PATH];
    char staging[DASH_MAX_PATH];
    char err[160];
    char msg[320];
    size_t written = 0;

    (void)data;
    err[0] = '\0';

#ifndef NXDK
    set_status(UPDATE_FAILED, "Install the Xbox build on the console.");
    worker_running = 0;
    return 0;
#else
    if (!dash_fs_running_path(running, sizeof(running)) ||
        strlen(running) + 8 >= sizeof(staging))
    {
        set_status(UPDATE_FAILED, "Could not find the running dashboard.");
        worker_running = 0;
        return 0;
    }
    snprintf(staging, sizeof(staging), "%s.update", running);
    remove(staging);

    set_status(UPDATE_DOWNLOADING, "Downloading the new HorizonX build...");
    if (!dash_https_get_file(asset_url, staging, UPDATE_XBE_MAX, &written,
                             progress_cb, NULL, err, sizeof(err)))
    {
        remove(staging);
        snprintf(msg, sizeof(msg), "Download failed.\n%s\nThe current build was left in place.",
                 err[0] ? err : "Unknown error");
        set_status(UPDATE_FAILED, msg);
        worker_running = 0;
        return 0;
    }
    if (written < 4096 || !file_looks_like_xbe(staging))
    {
        remove(staging);
        set_status(UPDATE_FAILED, "Downloaded file is not a dashboard XBE.\nThe current build was left in place.");
        worker_running = 0;
        return 0;
    }
    if (!replace_running_dashboard(staging, err, sizeof(err)))
    {
        remove(staging);
        snprintf(msg, sizeof(msg), "%s.\nThe current build was left in place.", err);
        set_status(UPDATE_FAILED, msg);
        worker_running = 0;
        return 0;
    }

    set_status(UPDATE_DOWNLOADING, "Install finished. Relaunching HorizonX...");
    lvgl_getlock();
    lv_set_quit(LV_QUIT_OTHER);
    lvgl_removelock();
    worker_running = 0;
    return 0;
#endif
}

static void refresh_label(lv_timer_t *timer)
{
    char text[320];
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

    if (now == UPDATE_READY && install_requested)
    {
        install_requested = 0;
        if (!worker_running)
        {
            worker_running = 1;
            set_status(UPDATE_DOWNLOADING, "Downloading the new HorizonX build...");
            SDL_CreateThreadWithStackSize(install_thread, "hx_update_install", 128 * 1024, NULL);
        }
    }
}

static void status_key(lv_event_t *event)
{
    lv_key_t key = *((lv_key_t *)lv_event_get_param(event));
    if (key == LV_KEY_ENTER && phase == UPDATE_READY && !worker_running)
        install_requested = 1;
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
    if (worker_running)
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
    install_requested = 0;
    latest_tag[0] = '\0';
    set_status(UPDATE_CHECKING, "Checking GitHub for a newer HorizonX release...");
    lv_label_set_text(status_label, status_text);

    if (status_timer)
        lv_timer_del(status_timer);
    status_timer = lv_timer_create(refresh_label, 200, NULL);

    worker_running = 1;
    thread = SDL_CreateThreadWithStackSize(check_thread, "hx_update_check", 128 * 1024, NULL);
    if (thread == NULL)
    {
        worker_running = 0;
        set_status(UPDATE_FAILED, "Could not start the update check.");
        lv_label_set_text(status_label, status_text);
    }
    else
    {
        SDL_DetachThread(thread);
    }
}
