// SPDX-License-Identifier: MIT
// Themes live in the HorizonX data folder. A missing or broken theme
// falls back to the built-in Everforest look.

#include "sodiumx.h"
#include "dash_theme.h"

#include <stdio.h>
#include <stdlib.h>

#define THEME_MAX 12
#define THEME_NAME_LEN 32

static char theme_names[THEME_MAX][THEME_NAME_LEN];
static int theme_count = 1; /* Built-in */
static char selected_name[THEME_NAME_LEN];
static uint8_t theme_index;
static bool wallpaper_enabled = false;
static lv_obj_t *wallpaper_parent;
static lv_obj_t *wallpaper_img;
static uintptr_t wallpaper_request;
static void *wallpaper_job;
static lv_img_dsc_t wallpaper_dsc;
static void *wallpaper_mem;
static char applied_name[THEME_NAME_LEN];
static bool applied_wallpaper;

static const char *data_root(void)
{
#ifdef NXDK
    return "E:\\UDATA\\SodiumX";
#else
    return ".";
#endif
}

static void join_path(char *out, size_t out_len, const char *a, const char *b)
{
    lv_snprintf(out, out_len, "%s%c%s", a, DASH_PATH_SEPARATOR, b);
}

static void themes_dir(char *out, size_t out_len)
{
    join_path(out, out_len, data_root(), "themes");
}

static bool name_ok(const char *name)
{
    if (name == NULL || name[0] == '\0' || strlen(name) >= THEME_NAME_LEN)
        return false;
    for (const char *p = name; *p; p++)
    {
        char c = *p;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == ' ')
            continue;
        return false;
    }
    return true;
}

static int pref_cb(void *param, int argc, char **argv, char **azColName)
{
    (void)azColName;
    char *dst = param;
    if (argc > 0 && argv && argv[0] && dst)
    {
        strncpy(dst, argv[0], THEME_NAME_LEN - 1);
        dst[THEME_NAME_LEN - 1] = '\0';
    }
    return 0;
}

static int pref_flag_cb(void *param, int argc, char **argv, char **azColName)
{
    (void)azColName;
    bool *flag = param;
    if (argc > 0 && argv && argv[0] && flag)
        *flag = atoi(argv[0]) != 0;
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

static bool parse_accent(const char *text, lv_color_t *out)
{
    unsigned int rgb = 0;
    if (text == NULL || out == NULL)
        return false;
    if (text[0] == '#')
        text++;
    if (strlen(text) != 6)
        return false;
    for (int i = 0; i < 6; i++)
    {
        char c = text[i];
        unsigned int nibble;
        if (c >= '0' && c <= '9') nibble = (unsigned int)(c - '0');
        else if (c >= 'a' && c <= 'f') nibble = (unsigned int)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') nibble = (unsigned int)(c - 'A' + 10);
        else return false;
        rgb = (rgb << 4) | nibble;
    }
    *out = lv_color_hex(rgb);
    return true;
}

static bool theme_accent_from_folder(const char *name, lv_color_t *out)
{
    char dir[DASH_MAX_PATH];
    char path[DASH_MAX_PATH];
    char errbuf[128];
    FILE *fp;
    toml_table_t *tbl;
    toml_datum_t accent;
    bool ok = false;

    if (!name_ok(name) || strcmp(name, "Built-in") == 0)
        return false;

    themes_dir(dir, sizeof(dir));
    lv_snprintf(path, sizeof(path), "%s%c%s%ctheme.toml",
                dir, DASH_PATH_SEPARATOR, name, DASH_PATH_SEPARATOR);

    fp = fopen(path, "rb");
    if (fp == NULL)
        return false;
    tbl = toml_parse_file(fp, errbuf, sizeof(errbuf));
    fclose(fp);
    if (tbl == NULL)
        return false;
    accent = toml_string_in(tbl, "accent");
    if (accent.ok)
        ok = parse_accent(accent.u.s, out);
    if (accent.ok)
        lv_mem_free(accent.u.s);
    toml_free(tbl);
    return ok;
}

static void scan_themes(void)
{
    char dir[DASH_MAX_PATH];
    char search[DASH_MAX_PATH];
    WIN32_FIND_DATA findData;
    HANDLE hFind;

    theme_count = 1;
    strncpy(theme_names[0], "Built-in", THEME_NAME_LEN - 1);
    theme_names[0][THEME_NAME_LEN - 1] = '\0';

    themes_dir(dir, sizeof(dir));
    lv_snprintf(search, sizeof(search), "%s%c*", dir, DASH_PATH_SEPARATOR);
    hFind = FindFirstFileA(search, &findData);
    if (hFind == INVALID_HANDLE_VALUE)
        return;

    do
    {
        if (strcmp(findData.cFileName, ".") == 0 || strcmp(findData.cFileName, "..") == 0)
            continue;
        if ((findData.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0)
            continue;
        if (!name_ok(findData.cFileName))
            continue;
        if (theme_count >= THEME_MAX)
            break;
        strncpy(theme_names[theme_count], findData.cFileName, THEME_NAME_LEN - 1);
        theme_names[theme_count][THEME_NAME_LEN - 1] = '\0';
        theme_count++;
    } while (FindNextFileA(hFind, &findData) != 0);
    FindClose(hFind);
}

static int index_for_name(const char *name)
{
    for (int i = 0; i < theme_count; i++)
    {
        if (strcmp(theme_names[i], name) == 0)
            return i;
    }
    return 0;
}

void dash_theme_init(void)
{
    char themes[DASH_MAX_PATH];

    db_command_with_callback(
        "CREATE TABLE IF NOT EXISTS horizonx_prefs (key TEXT PRIMARY KEY, value TEXT)",
        NULL, NULL);

    selected_name[0] = '\0';
    db_command_with_callback("SELECT value FROM horizonx_prefs WHERE key = \"theme\"",
                             pref_cb, selected_name);
    db_command_with_callback("SELECT value FROM horizonx_prefs WHERE key = \"wallpaper\"",
                             pref_flag_cb, &wallpaper_enabled);

#ifdef NXDK
    CreateDirectoryA("E:\\UDATA\\SodiumX", NULL);
#endif
    themes_dir(themes, sizeof(themes));
    CreateDirectoryA(themes, NULL);

    scan_themes();
    /* A missing or unnamed theme falls back to the built-in look. */
    if (selected_name[0] == '\0' ||
        (strcmp(selected_name, "Built-in") != 0 && index_for_name(selected_name) == 0))
    {
        strncpy(selected_name, "Built-in", sizeof(selected_name) - 1);
    }
    selected_name[sizeof(selected_name) - 1] = '\0';
    theme_index = (uint8_t)index_for_name(selected_name);
    strncpy(applied_name, selected_name, sizeof(applied_name) - 1);
    applied_wallpaper = wallpaper_enabled;
}

lv_color_t dash_theme_accent(lv_color_t fallback)
{
    lv_color_t accent;
    if (theme_accent_from_folder(selected_name, &accent))
        return accent;
    return fallback;
}

static void wallpaper_clear_locked(void)
{
    if (wallpaper_img && lv_obj_is_valid(wallpaper_img))
        lv_obj_del(wallpaper_img);
    wallpaper_img = NULL;
    if (wallpaper_mem)
    {
        lv_img_cache_invalidate_src(&wallpaper_dsc);
        free(wallpaper_mem);
        wallpaper_mem = NULL;
    }
}

static void wallpaper_done(void *img, void *mem, int w, int h, void *user_data)
{
    lvgl_getlock();
    bool current = (uintptr_t)user_data == wallpaper_request;
    if (current) wallpaper_job = NULL;
    if (!current || !wallpaper_enabled || !wallpaper_parent || !img || w <= 0 || h <= 0)
    {
        free(mem);
        lvgl_removelock();
        return;
    }
    wallpaper_clear_locked();
    wallpaper_mem = mem;
    lv_memset(&wallpaper_dsc, 0, sizeof(wallpaper_dsc));
    wallpaper_dsc.header.cf = LV_IMG_CF_TRUE_COLOR;
    if (DASH_JPEG_BPP * 8 != LV_COLOR_DEPTH)
        wallpaper_dsc.header.cf = DASH_JPEG_BPP == 2 ? LV_IMG_CF_RGB565 : LV_IMG_CF_RGBA8888;
    wallpaper_dsc.header.w = w;
    wallpaper_dsc.header.h = h;
    wallpaper_dsc.data_size = (uint32_t)w * h * DASH_JPEG_BPP;
    wallpaper_dsc.data = img;

    /* The opaque fill paints first, then this child. All other dashboard
     * layers remain above it, including the optional cover-art wash. */
    wallpaper_img = lv_img_create(wallpaper_parent);
    lv_img_set_src(wallpaper_img, &wallpaper_dsc);
    lv_img_set_size_mode(wallpaper_img, LV_IMG_SIZE_MODE_REAL);
    int zoom_w = (lv_disp_get_hor_res(NULL) * 256 + w - 1) / w;
    int zoom_h = (lv_disp_get_ver_res(NULL) * 256 + h - 1) / h;
    lv_img_set_zoom(wallpaper_img, LV_MIN(UINT16_MAX, LV_MAX(zoom_w, zoom_h)));
    lv_obj_center(wallpaper_img);
    lv_obj_clear_flag(wallpaper_img, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lvgl_removelock();
}

static bool file_exists(const char *path)
{
    DWORD attr = GetFileAttributes(path);
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

static void refresh_wallpaper(void)
{
    char path[DASH_MAX_PATH];
    char dir[DASH_MAX_PATH];
    ++wallpaper_request;
    if (wallpaper_job)
    {
        jpeg_decoder_abort(wallpaper_job);
        wallpaper_job = NULL;
    }
    wallpaper_clear_locked();
    if (!wallpaper_enabled || !wallpaper_parent) return;

    /* Prefer wallpaper.jpg beside the selected theme, then the data folder. */
    if (selected_name[0] && strcmp(selected_name, "Built-in") != 0 && name_ok(selected_name))
    {
        themes_dir(dir, sizeof(dir));
        lv_snprintf(path, sizeof(path), "%s%c%s%cwallpaper.jpg",
                    dir, DASH_PATH_SEPARATOR, selected_name, DASH_PATH_SEPARATOR);
        if (file_exists(path))
        {
            wallpaper_job = jpeg_decoder_queue(path, wallpaper_done, (void *)wallpaper_request);
            return;
        }
    }

    join_path(path, sizeof(path), data_root(), "wallpaper.jpg");
    if (file_exists(path))
        wallpaper_job = jpeg_decoder_queue(path, wallpaper_done, (void *)wallpaper_request);
}

void dash_theme_attach(lv_obj_t *background)
{
    wallpaper_parent = background;
    refresh_wallpaper();
}

int dash_theme_count(void)
{
    scan_themes();
    theme_index = (uint8_t)index_for_name(selected_name);
    return theme_count;
}

const char *dash_theme_label(int index)
{
    if (index < 0 || index >= theme_count)
        return "Built-in";
    return theme_names[index];
}

int dash_theme_selected(void)
{
    return index_for_name(selected_name);
}

void dash_theme_select(int index)
{
    if (index < 0 || index >= theme_count)
        index = 0;
    strncpy(selected_name, theme_names[index], sizeof(selected_name) - 1);
    selected_name[sizeof(selected_name) - 1] = '\0';
    theme_index = (uint8_t)index;
}

uint8_t *dash_theme_index_ptr(void)
{
    return &theme_index;
}

bool *dash_theme_wallpaper_ptr(void)
{
    return &wallpaper_enabled;
}

void dash_theme_save(void)
{
    char flag[4];
    dash_theme_select(theme_index);
    pref_set("theme", selected_name);
    lv_snprintf(flag, sizeof(flag), "%d", wallpaper_enabled ? 1 : 0);
    pref_set("wallpaper", flag);
}

void dash_theme_apply(void)
{
    bool theme_changed = strcmp(applied_name, selected_name) != 0;
    bool wallpaper_changed = applied_wallpaper != wallpaper_enabled;
    strncpy(applied_name, selected_name, sizeof(applied_name) - 1);
    applied_name[sizeof(applied_name) - 1] = '\0';
    applied_wallpaper = wallpaper_enabled;

    if (theme_changed)
    {
        lv_color_t fallback = dash_accent_from_enum(
            dash_settings.accent_index < ACCENT_MAX ? dash_settings.accent_index : ACCENT_GREEN);
        dash_refresh_accent(dash_theme_accent(fallback));
    }
    if (theme_changed || wallpaper_changed)
        refresh_wallpaper();
}
