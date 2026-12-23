// SPDX-License-Identifier: MIT
// SPDX-FileCopyrightText: 2022 Ryzee119

#include "sodiumx.h"
#include "dash_fileops.h"
#include <limits.h>
#include <errno.h>
#ifdef NXDK
#include <winerror.h>
#endif


static int recent_title_exists_cb(void *param, int argc, char **argv, char **azColName)
{
    (void)argc; (void)argv; (void)azColName;
    int *db_id = param;
    *db_id = atoi(argv[0]);
    return 0;
}


bool dash_launcher_is_xbe(const char *file_path, char *title, char *title_id)
{
    const int extlen = 4; //".xbe"
    int slen = strlen(file_path);
    if (slen > extlen)
    {
        const char *ext = file_path + slen - extlen;
        if (strcasecmp(ext, ".xbe") == 0)
        {
            bool ret = false;
            char *folder_path = lv_strdup(file_path);
            char *last = strrchr(folder_path, DASH_PATH_SEPARATOR);
            if (last != NULL)
            {
                last[0] = '\0'; // Knock off file name
                ret = db_xbe_parse(file_path, folder_path, title, title_id);
            }
            lv_mem_free(folder_path);
            return ret;
        }
    }
    return false;
}

// Ignore the numeric part in names such as "Halo 2.1.iso" and "Halo 2.02.iso".
static size_t image_stem_length(const char *name, const char *ext)
{
    const char *number = ext;
    while (number > name && number[-1] >= '0' && number[-1] <= '9')
        --number;
    if (number < ext && number > name + 1 && number[-1] == '.')
        return number - name - 1;
    return ext - name;
}

int dash_launcher_image_slice(const char *name)
{
    const char *ext = strrchr(name, '.');
    if (!ext || ext == name || (strcasecmp(ext, ".iso") &&
        strcasecmp(ext, ".cso") && strcasecmp(ext, ".cci")))
        return -1;
    const char *stem_end = name + image_stem_length(name, ext);
    if (stem_end == ext) return 0;
    int slice = 0;
    for (const char *p = stem_end + 1; p < ext; ++p)
    {
        int digit = *p - '0';
        if (slice > (INT_MAX - 1 - digit) / 10) return -1;
        slice = slice * 10 + digit;
    }
    return slice + 1;
}

bool dash_launcher_is_iso(const char *file_path, char *title, char *title_id)
{
    const char *name = dash_fs_basename(file_path);
    const char *ext = strrchr(name, '.');
    if (dash_launcher_image_slice(name) < 0)
        return false;

    if (title)
    {
        size_t len = LV_MIN(image_stem_length(name, ext), MAX_META_LEN - 1);
        memcpy(title, name, len);
        title[len] = '\0';
    }

    if (title_id)
    {
        // Keep the same path-based ID used by the file browser.
        uint32_t title_id_hash = 5281;
        const char *str = file_path;
        int c;
        while ((c = *str++))
            title_id_hash = ((title_id_hash << 5) + c) + c;
        sprintf(title_id, "%08x", title_id_hash);
    }
    return true;
}

static bool same_image(const char *selected_name, const char *candidate)
{
    if (strcasecmp(selected_name, candidate) == 0)
        return true;

    const char *ext = strrchr(selected_name, '.');
    const char *other_ext = strrchr(candidate, '.');
    if (!ext || !other_ext || strcasecmp(ext, other_ext) != 0)
        return false;

    size_t stem = image_stem_length(selected_name, ext);
    size_t other_stem = image_stem_length(candidate, other_ext);
    // Standalone images are never slices of a neighbouring image.
    return selected_name + stem != ext && candidate + other_stem != other_ext &&
           stem == other_stem && SDL_strncasecmp(selected_name, candidate, stem) == 0;
}

/* Use the same bounded, numerically ordered set for preflight and mount. */
unsigned dash_launcher_image_parts(const char *path, dash_image_part_t *parts)
{
    char dir[DASH_MAX_PATH], search[DASH_MAX_PATH];
    const char *selected = dash_fs_basename(path);
    if (!parts || dash_launcher_image_slice(selected) < 0 ||
        !dash_fs_parent(path, dir, sizeof(dir)) ||
        !dash_fs_join(search, sizeof(search), dir, "*"))
        return 0;
    WIN32_FIND_DATA data;
    HANDLE find = FindFirstFileA(search, &data);
    if (find == INVALID_HANDLE_VALUE) return 0;
    unsigned count = 0;
    bool found = false, complete = false;
    for (;;)
    {
        const char *name = data.cFileName;
        if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && same_image(selected, name))
        {
            int slice = dash_launcher_image_slice(name);
            if (slice < 0 || count == DASH_MAX_IMAGE_SLICES || strlen(name) >= sizeof(parts[0].name))
                break;
            unsigned pos = count;
            while (pos && parts[pos - 1].slice > slice)
            {
                parts[pos] = parts[pos - 1];
                --pos;
            }
            if (pos && parts[pos - 1].slice == slice) break;
            parts[pos].slice = slice;
            strcpy(parts[pos].name, name);
            ++count;
            if (!strcasecmp(selected, name)) found = true;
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
    return FindClose(find) && complete && found ? count : 0;
}

bool dash_launcher_is_launchable(const char *file_path)
{
    if (dash_launcher_is_xbe(file_path, NULL, NULL))
    {
        return true;
    }
    #ifdef NXDK
    if (dash_launcher_is_iso(file_path, NULL, NULL))
    {
        dash_image_part_t parts[DASH_MAX_IMAGE_SLICES];
        if (!dash_launcher_image_parts(file_path, parts))
        {
            lv_label_set_text(lv_label_create(container_open()), "Missing, duplicate or too many disc image parts.");
            return false;
        }
        uint32_t supported_isos = platform_iso_supported();
        const char *ext = file_path + strlen(file_path) - 4;
        if (strcasecmp(ext, ".cci") == 0 && (supported_isos & PLATFORM_XBOX_CCI_SUPPORTED) == 0)
        {
            //Tried to launch CCI on unsupported BIOS
            lv_label_set_text(lv_label_create(container_open()), "ERROR: Tried to launch CCI on unsupported BIOS");
            return false;
        }
        else if (strcasecmp(ext, ".cso") == 0 && (supported_isos & PLATFORM_XBOX_CSO_SUPPORTED) == 0)
        {
            //Tried to launch CSO on unsupported BIOS
            lv_label_set_text(lv_label_create(container_open()), "ERROR: Tried to launch CSO on unsupported BIOS");
            return false;
        }
        else if (strcasecmp(ext, ".iso") == 0 && (supported_isos & PLATFORM_XBOX_ISO_SUPPORTED) == 0)
        {
            //Tried to launch ISO on unsupported BIOS
            lv_label_set_text(lv_label_create(container_open()), "ERROR: Tried to launch ISO on unsupported BIOS");
            return false;
        }
        return true;
    }
    #endif
    return false;
}

static char parental_launch_path[DASH_MAX_PATH];

static void parental_launch_continue(void)
{
    dash_parental_allow_next_launch();
    dash_launcher_go(parental_launch_path);
}

void dash_launcher_go(const char *selected_path)
{
    static const char *no_meta = "No Meta-Data";
    char smb_err[96];

    if (dash_smb_is_cache_path(selected_path) &&
        !dash_smb_prepare_launch(selected_path, smb_err, sizeof(smb_err)))
    {
        lv_obj_t *window = container_open();
        lv_obj_t *label = lv_label_create(window);
        lv_label_set_text(label, smb_err[0] ? smb_err : "Could not open the network game.");
        lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(label, 480);
        return;
    }

    if (!selected_path || !*selected_path || strlen(selected_path) >= sizeof(((launch_param_t *)0)->selected_path) ||
        strlen(selected_path) >= DASH_MAX_PATH) return;
    if (dash_parental_is_locked(selected_path) && !dash_parental_consume_launch_pass())
    {
        strncpy(parental_launch_path, selected_path, sizeof(parental_launch_path) - 1);
        parental_launch_path[sizeof(parental_launch_path) - 1] = '\0';
        dash_parental_challenge(parental_launch_continue);
        return;
    }
    char cmd[SQL_MAX_COMMAND_LEN];
    char time_str[20];
    launch_param_t *launch_params = lv_mem_alloc(sizeof(launch_param_t));

    platform_get_iso8601_time(time_str);

    strcpy(launch_params->selected_path, selected_path);

    if (dash_launcher_is_xbe(selected_path, launch_params->title, launch_params->title_id) == false)
    {
        if (dash_launcher_is_iso(selected_path, launch_params->title, launch_params->title_id) == false)
        {
            lv_mem_free(launch_params);
            return;
        }
    }

    // See if the launch paths exists in page "Recent"
    const char *query = "SELECT " SQL_TITLE_DB_ID " FROM " SQL_TITLES_NAME
                        " WHERE " SQL_TITLE_LAUNCH_PATH "= \"%s\" AND " SQL_TITLE_PAGE " = \"__RECENT__\"";
    lv_snprintf(cmd, sizeof(cmd), query, launch_params->selected_path);
    int db_id = -1;
    db_command_with_callback(cmd, recent_title_exists_cb, &db_id);
    if (db_id >= 0)
    {
        // If it does, update the LAUNCH_DATETIME to now
        lv_snprintf(cmd, sizeof(cmd), SQL_TITLE_SET_LAST_LAUNCH_DATETIME, time_str, db_id);
        db_command_with_callback(cmd, NULL, NULL);
    }
    else
    {
        // Otherwise add it to a page called "Recent" with current LAUNCH_DATETIME
        db_insert(SQL_TITLE_INSERT, SQL_TITLE_INSERT_CNT, SQL_TITLE_INSERT_FORMAT,
            launch_params->title_id,
            launch_params->title,
            launch_params->selected_path,
            "__RECENT__",
            no_meta,
            no_meta,
            no_meta,
            no_meta,
            time_str,
            "0.0");
    }

    // Trigger backup before launch (non-blocking — will run until app exits)
    if (dash_settings.backup_before_launch && dash_settings.backup_server[0]) {
        dash_backup_start();
    }

    // Setup launch path then quit
    strcpy(dash_launch_path, launch_params->selected_path);
    dash_music_stop();
    lv_set_quit(LV_QUIT_OTHER);

    lv_mem_free(launch_params);
    return;
}
