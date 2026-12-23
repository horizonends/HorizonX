// SPDX-License-Identifier: MIT
// Plays a short WAV from the focused game folder when Background Music is on.

#include "sodiumx.h"
#include "dash_music.h"

#include <stdio.h>
#include <stdlib.h>

/* lwIP defines close(s) as a socket macro. SDL_RWclose expands to the
 * stream's close member on NXDK, which must keep its original name. */
#ifdef NXDK
#undef close
#endif

#define MUSIC_MAX_BYTES (2 * 1024 * 1024)

static bool music_enabled = false;
static uint8_t music_volume = 70;
static uint8_t playback_volume = 70; /* guarded by music_mutex */
static uint8_t ui_volume = 70;
static bool audio_ready = false;
static SDL_AudioDeviceID audio_dev;
static SDL_AudioSpec have_spec;
static Uint8 *wav_buf;
static Uint32 wav_len;
static Uint32 wav_pos;
static char playing_path[DASH_MAX_PATH];
static SDL_mutex *music_mutex;

static int pref_cb(void *param, int argc, char **argv, char **azColName)
{
    (void)azColName;
    char *dst = param;
    if (argc > 0 && argv && argv[0] && dst)
    {
        strncpy(dst, argv[0], 15);
        dst[15] = '\0';
    }
    return 0;
}

static void pref_set(const char *key, const char *value)
{
    char cmd[SQL_MAX_COMMAND_LEN];
    lv_snprintf(cmd, sizeof(cmd),
                "INSERT OR REPLACE INTO horizonx_prefs (key, value) VALUES (\"%s\", \"%s\")",
                key, value ? value : "");
    db_command_with_callback(cmd, NULL, NULL);
}

static int launch_cb(void *param, int argc, char **argv, char **azColName)
{
    (void)azColName;
    char *dst = param;
    if (argc > 0 && argv && argv[0] && dst)
    {
        strncpy(dst, argv[0], DASH_MAX_PATH - 1);
        dst[DASH_MAX_PATH - 1] = '\0';
    }
    return 0;
}

static bool file_exists(const char *path)
{
    DWORD attr = GetFileAttributes(path);
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

static void music_lock(void)
{
    if (music_mutex)
        SDL_LockMutex(music_mutex);
}

static void music_unlock(void)
{
    if (music_mutex)
        SDL_UnlockMutex(music_mutex);
}

static void audio_cb(void *userdata, Uint8 *stream, int len)
{
    (void)userdata;
    SDL_memset(stream, 0, len);
    music_lock();
    if (wav_buf == NULL || wav_len == 0)
    {
        music_unlock();
        return;
    }

    int filled = 0;
    int volume = (int)playback_volume * SDL_MIX_MAXVOLUME / 100;
    while (filled < len)
    {
        Uint32 remain = wav_len - wav_pos;
        Uint32 chunk = (Uint32)(len - filled);
        if (chunk > remain)
            chunk = remain;
        SDL_MixAudioFormat(stream + filled, wav_buf + wav_pos, have_spec.format,
                           chunk, volume);
        filled += (int)chunk;
        wav_pos += chunk;
        if (wav_pos >= wav_len)
            wav_pos = 0;
    }
    music_unlock();
}

static void unload_wav_locked(void)
{
    if (wav_buf)
    {
        SDL_FreeWAV(wav_buf);
        wav_buf = NULL;
    }
    wav_len = 0;
    wav_pos = 0;
    playing_path[0] = '\0';
}

static bool ensure_audio(const SDL_AudioSpec *want)
{
    if (!audio_ready)
    {
        if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0)
            return false;
        audio_ready = true;
    }

    if (audio_dev != 0 &&
        have_spec.freq == want->freq &&
        have_spec.format == want->format &&
        have_spec.channels == want->channels)
        return true;

    if (audio_dev != 0)
    {
        SDL_CloseAudioDevice(audio_dev);
        audio_dev = 0;
    }

    SDL_AudioSpec desired = *want;
    desired.samples = 1024;
    desired.callback = audio_cb;
    desired.userdata = NULL;
    audio_dev = SDL_OpenAudioDevice(NULL, 0, &desired, &have_spec, 0);
    if (audio_dev == 0)
        return false;
    SDL_PauseAudioDevice(audio_dev, 0);
    return true;
}

static bool find_track(const char *launch_path, char *out, size_t out_len)
{
    char folder[DASH_MAX_PATH];
    char *sep;

    if (launch_path == NULL || launch_path[0] == '\0')
        return false;
    strncpy(folder, launch_path, sizeof(folder) - 1);
    folder[sizeof(folder) - 1] = '\0';
    sep = strrchr(folder, DASH_PATH_SEPARATOR);
    if (sep == NULL)
        return false;
    *sep = '\0';

    lv_snprintf(out, out_len, "%s%chorizonx.wav", folder, DASH_PATH_SEPARATOR);
    if (file_exists(out))
        return true;
    lv_snprintf(out, out_len, "%s%ctheme.wav", folder, DASH_PATH_SEPARATOR);
    if (file_exists(out))
        return true;

    /* Optional theme music when the game folder has no track. */
    if (dash_theme_selected() > 0)
    {
#ifdef NXDK
        lv_snprintf(out, out_len, "E:\\UDATA\\SodiumX\\themes\\%s\\music.wav",
                    dash_theme_label(dash_theme_selected()));
#else
        lv_snprintf(out, out_len, "./themes/%s/music.wav",
                    dash_theme_label(dash_theme_selected()));
#endif
        if (file_exists(out))
            return true;
    }
    return false;
}

static void play_file(const char *path)
{
    SDL_AudioSpec spec;
    Uint8 *buf = NULL;
    Uint32 len = 0;

    if (path && playing_path[0] && strcmp(playing_path, path) == 0 && wav_buf)
        return;

    /* Once focus changes, no failure loading the new track should leave
     * the previous title playing. Check the file size before allocating. */
    dash_music_stop();
    if (!path || !*path) return;
    SDL_RWops *source = SDL_RWFromFile(path, "rb");
    if (!source) return;
    Sint64 file_size = SDL_RWsize(source);
    if (file_size <= 0 || file_size > MUSIC_MAX_BYTES + 4096)
    {
        SDL_RWclose(source);
        return;
    }
    if (SDL_LoadWAV_RW(source, 1, &spec, &buf, &len) == NULL)
        return;
    if (len == 0 || len > MUSIC_MAX_BYTES)
    {
        SDL_FreeWAV(buf);
        return;
    }

    /* Open the device before taking the music lock. The audio callback
     * also takes that lock, and SDL mutexes are not recursive. */
    if (!ensure_audio(&spec))
    {
        SDL_FreeWAV(buf);
        return;
    }

    music_lock();
    playback_volume = music_volume;
    wav_buf = buf;
    wav_len = len;
    wav_pos = 0;
    strncpy(playing_path, path, sizeof(playing_path) - 1);
    playing_path[sizeof(playing_path) - 1] = '\0';
    music_unlock();
}

void dash_music_init(void)
{
    char value[16];

    if (music_mutex == NULL)
        music_mutex = SDL_CreateMutex();

    db_command_with_callback(
        "CREATE TABLE IF NOT EXISTS horizonx_prefs (key TEXT PRIMARY KEY, value TEXT)",
        NULL, NULL);

    value[0] = '\0';
    db_command_with_callback("SELECT value FROM horizonx_prefs WHERE key = \"music\"",
                             pref_cb, value);
    music_enabled = (value[0] == '1');

    value[0] = '\0';
    db_command_with_callback("SELECT value FROM horizonx_prefs WHERE key = \"music_volume\"",
                             pref_cb, value);
    if (value[0])
    {
        int v = atoi(value);
        if (v < 0) v = 0;
        if (v > 100) v = 100;
        music_volume = (uint8_t)v;
    }

    value[0] = '\0';
    db_command_with_callback("SELECT value FROM horizonx_prefs WHERE key = \"ui_volume\"",
                             pref_cb, value);
    if (value[0])
    {
        int v = atoi(value);
        if (v < 0) v = 0;
        if (v > 100) v = 100;
        ui_volume = (uint8_t)v;
    }
}

void dash_music_stop(void)
{
    music_lock();
    unload_wav_locked();
    music_unlock();
}

void dash_music_focus_title(int db_id)
{
    char launch[DASH_MAX_PATH];
    char track[DASH_MAX_PATH];
    char cmd[SQL_MAX_COMMAND_LEN];

    if (!music_enabled || db_id < 0)
    {
        dash_music_stop();
        return;
    }

    launch[0] = '\0';
    lv_snprintf(cmd, sizeof(cmd), SQL_TITLE_GET_LAUNCH_PATH, db_id);
    db_command_with_callback(cmd, launch_cb, launch);
    if (launch[0] == '\0' || !find_track(launch, track, sizeof(track)))
    {
        dash_music_stop();
        return;
    }
    play_file(track);
}

bool *dash_music_enabled_ptr(void)
{
    return &music_enabled;
}

uint8_t *dash_music_volume_ptr(void)
{
    return &music_volume;
}

uint8_t *dash_music_ui_volume_ptr(void)
{
    return &ui_volume;
}

void dash_music_save(void)
{
    char value[8];
    pref_set("music", music_enabled ? "1" : "0");
    lv_snprintf(value, sizeof(value), "%u", (unsigned)music_volume);
    pref_set("music_volume", value);
    lv_snprintf(value, sizeof(value), "%u", (unsigned)ui_volume);
    pref_set("ui_volume", value);
}

void dash_music_apply_settings(void)
{
    music_lock();
    playback_volume = music_volume;
    if (!music_enabled) unload_wav_locked();
    music_unlock();
}

void dash_music_shutdown(void)
{
    if (audio_dev)
    {
        SDL_CloseAudioDevice(audio_dev);
        audio_dev = 0;
    }
    dash_music_stop();
    if (music_mutex) SDL_DestroyMutex(music_mutex);
    music_mutex = NULL;
}
