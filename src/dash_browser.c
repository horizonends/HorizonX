// SPDX-License-Identifier: MIT
// SPDX-FileCopyrightText: 2022 Ryzee119

#include "sodiumx.h"
#include "dash_anim.h"
#include "dash_fileops.h"

#define FOLDER_COLOR "#F2E25D"
#define FILE_COLOR "#FFFFFF"

typedef struct list_item
{
    char *item;
    uint8_t is_dir;
} list_item_t;

static int list_dir(const char *path, list_item_t *list, int *cnt);

typedef struct
{
    char *cwd;
    list_item_t *list;
    lv_obj_t *file_list_container;
    int item_cnt;
    int selected;
    browser_item_selection_cb cb;
    lv_obj_t *overlay;
    lv_obj_t *panel;
    lv_obj_t *breadcrumb_label;
    lv_obj_t *status_label;
    lv_obj_t **row_objs;
    bool manage;
} dash_browser_info_t;

enum
{
    CLIP_NONE = 0,
    CLIP_COPY,
    CLIP_MOVE
};

static dash_browser_info_t *active_browser = NULL;
static bool browser_manage_mode = false;
static int clip_mode = CLIP_NONE;
static int clip_is_dir = 0;
static char clip_path[DASH_MAX_PATH];
static char pending_path[DASH_MAX_PATH];
static char name_buf[64];

static void browser_update_selection(dash_browser_info_t *dinfo);
static void browser_close(dash_browser_info_t *dinfo);
static void browser_open_internal(const char *path, browser_item_selection_cb cb, bool manage, int selected);
static void browser_reload(void);
static void browser_set_status(const char *text);

static bool browser_has_selection(dash_browser_info_t *dinfo)
{
    return dinfo && dinfo->item_cnt > 0 && dinfo->selected >= 0 && dinfo->selected < dinfo->item_cnt;
}

static bool browser_selected_path(dash_browser_info_t *dinfo, char *out, size_t out_len)
{
    if (!browser_has_selection(dinfo))
        return false;
    return dash_fs_join(out, out_len, dinfo->cwd, dinfo->list[dinfo->selected].item);
}

/* ============================================================
 *  Row highlight
 * ============================================================ */
static void browser_update_selection(dash_browser_info_t *dinfo)
{
    int i;
    for (i = 0; i < dinfo->item_cnt; i++)
    {
        lv_obj_remove_style(dinfo->row_objs[i], &file_row_selected_style, LV_PART_MAIN);
        lv_obj_add_style(dinfo->row_objs[i], &file_row_style, LV_PART_MAIN);
    }
    if (browser_has_selection(dinfo))
    {
        lv_obj_remove_style(dinfo->row_objs[dinfo->selected], &file_row_style, LV_PART_MAIN);
        lv_obj_add_style(dinfo->row_objs[dinfo->selected], &file_row_selected_style, LV_PART_MAIN);
        lv_obj_scroll_to_view(dinfo->row_objs[dinfo->selected], LV_ANIM_ON);
    }
}

static void browser_set_status(const char *text)
{
    if (active_browser && active_browser->status_label)
        lv_label_set_text(active_browser->status_label, text ? text : "");
}

/* ============================================================
 *  Close
 * ============================================================ */
static void browser_close(dash_browser_info_t *dinfo)
{
    int i;
    for (i = 0; i < dinfo->item_cnt; i++)
    {
        lv_mem_free(dinfo->list[i].item);
    }
    if (dinfo->list)
        lv_mem_free(dinfo->list);
    if (dinfo->row_objs)
        lv_mem_free(dinfo->row_objs);
    lv_mem_free(dinfo->cwd);

    if (dinfo->overlay)
    {
        lv_obj_del(dinfo->overlay);
    }
    if (active_browser == dinfo)
        active_browser = NULL;
    lv_mem_free(dinfo);
    dash_focus_pop_depth();
}

static void browser_reload(void)
{
    char cwd[DASH_MAX_PATH];
    browser_item_selection_cb cb;
    bool manage;
    int selected;

    if (active_browser == NULL)
        return;

    strncpy(cwd, active_browser->cwd, sizeof(cwd) - 1);
    cwd[sizeof(cwd) - 1] = '\0';
    cb = active_browser->cb;
    manage = active_browser->manage;
    selected = active_browser->selected;
    browser_close(active_browser);
    browser_open_internal(cwd, cb, manage, selected);
}

static void browser_go_up(dash_browser_info_t *dinfo)
{
    char parent[DASH_MAX_PATH];
    browser_item_selection_cb cb = dinfo->cb;
    bool manage = dinfo->manage;

    if (!dash_fs_parent(dinfo->cwd, parent, sizeof(parent)))
    {
        browser_close(dinfo);
        if (manage)
        {
            clip_mode = CLIP_NONE;
            clip_path[0] = '\0';
        }
        return;
    }
    browser_close(dinfo);
    browser_open_internal(parent, cb, manage, 0);
}

/* ============================================================
 *  File manager actions
 * ============================================================ */
static void fm_after_error(const char *msg)
{
    browser_set_status(msg);
}

/* Confirmation dialogs pop their own focus frame after the action returns. */
static void fm_reload_after_confirm(void *browser)
{
    if (browser && active_browser == browser)
        browser_reload();
}

static void fm_do_delete(void *param)
{
    (void)param;
    if (dash_fs_protect_level(pending_path) == DASH_FS_BLOCK)
    {
        fm_after_error("Cannot delete the running HorizonX dashboard.");
        return;
    }
    browser_set_status("Deleting...");
    lv_refr_now(NULL);
    if (!dash_fs_delete(pending_path))
    {
        fm_after_error("Delete failed.");
        return;
    }
    if (clip_mode != CLIP_NONE && strcmp(clip_path, pending_path) == 0)
    {
        clip_mode = CLIP_NONE;
        clip_path[0] = '\0';
    }
    lv_async_call(fm_reload_after_confirm, active_browser);
}

static void fm_confirm_delete(void)
{
    char msg[DASH_MAX_PATH + 80];
    int level = dash_fs_protect_level(pending_path);

    if (level == DASH_FS_BLOCK)
    {
        browser_set_status("Cannot delete the running HorizonX dashboard.");
        return;
    }
    if (level == DASH_FS_WARN)
    {
        lv_snprintf(msg, sizeof(msg), "Delete HorizonX dashboard data");
    }
    else if (dash_fs_is_dir(pending_path))
    {
        lv_snprintf(msg, sizeof(msg), "Delete folder \"%s\"", dash_fs_basename(pending_path));
    }
    else
    {
        lv_snprintf(msg, sizeof(msg), "Delete \"%s\"", dash_fs_basename(pending_path));
    }
    confirmbox_open(msg, fm_do_delete, NULL);
}

static void fm_finish_paste(bool replace)
{
    char dest[DASH_MAX_PATH];
    const char *base = dash_fs_basename(clip_path);

    if (active_browser == NULL || clip_mode == CLIP_NONE)
        return;
    if (!dash_fs_join(dest, sizeof(dest), active_browser->cwd, base))
    {
        fm_after_error("Destination path is too long.");
        return;
    }
    bool move = clip_mode == CLIP_MOVE;
    browser_set_status(move ? "Moving..." : "Copying...");
    lv_refr_now(NULL);

    char recovery[DASH_MAX_PATH], msg[DASH_MAX_PATH + 80];
    dash_transfer_result_t result = dash_fs_transfer(clip_path, dest, move, replace, recovery);
    switch (result)
    {
    case DASH_TRANSFER_FAILED:
        fm_after_error("Transfer failed. The original files were kept.");
        return;
    case DASH_TRANSFER_RECOVER:
        lv_snprintf(msg, sizeof(msg), "Replace failed. Original saved at %s", recovery);
        fm_after_error(msg);
        return;
    case DASH_TRANSFER_BACKUP:
        lv_snprintf(msg, sizeof(msg), "Copied. Old destination remains at %s", recovery);
        fm_after_error(msg);
        return;
    case DASH_TRANSFER_SOURCE_REMAINS:
        clip_mode = CLIP_NONE;
        clip_path[0] = '\0';
        fm_after_error("Copied. Some source files remain. Check both folders.");
        return;
    case DASH_TRANSFER_OK:
        if (move)
        {
            clip_mode = CLIP_NONE;
            clip_path[0] = '\0';
        }
        if (replace) lv_async_call(fm_reload_after_confirm, active_browser);
        else browser_reload();
        return;
    }
}

static void fm_do_paste_overwrite(void *param)
{
    (void)param;
    fm_finish_paste(true);
}

static void fm_paste(void)
{
    char dest[DASH_MAX_PATH];
    char msg[DASH_MAX_PATH + 48];

    if (active_browser == NULL)
        return;
    if (clip_mode == CLIP_NONE || clip_path[0] == '\0')
    {
        fm_after_error("Clipboard is empty.");
        return;
    }
    if (dash_fs_is_root(active_browser->cwd))
    {
        fm_after_error("Open a drive before pasting.");
        return;
    }
    if (!dash_fs_join(dest, sizeof(dest), active_browser->cwd, dash_fs_basename(clip_path)))
    {
        fm_after_error("Destination path is too long.");
        return;
    }
    if (!dash_fs_disjoint(clip_path, dest))
    {
        fm_after_error("Choose a destination outside the source folder and its parents.");
        return;
    }
    if (dash_fs_protect_level(dest) == DASH_FS_BLOCK)
    {
        fm_after_error("Cannot replace the running HorizonX dashboard.");
        return;
    }
    if (dash_fs_exists(dest))
    {
        lv_snprintf(msg, sizeof(msg), "Replace \"%s\"", dash_fs_basename(dest));
        confirmbox_open(msg, fm_do_paste_overwrite, NULL);
        return;
    }
    fm_finish_paste(false);
}

static void fm_rename_done(void)
{
    if (!dash_fs_valid_name(name_buf))
    {
        fm_after_error("That name is not valid.");
        return;
    }
    if (!dash_fs_rename(pending_path, name_buf, NULL, 0))
    {
        fm_after_error("Rename failed.");
        return;
    }
    browser_reload();
}

static void fm_new_folder_done(void)
{
    char dest[DASH_MAX_PATH];
    if (active_browser == NULL)
        return;
    if (!dash_fs_valid_name(name_buf))
    {
        fm_after_error("That name is not valid.");
        return;
    }
    if (!dash_fs_join(dest, sizeof(dest), active_browser->cwd, name_buf))
    {
        fm_after_error("Folder path is too long.");
        return;
    }
    if (dash_fs_exists(dest))
    {
        fm_after_error("That name already exists.");
        return;
    }
    if (!dash_fs_mkdir(dest))
    {
        fm_after_error("Could not create the folder.");
        return;
    }
    browser_reload();
}

static void fm_copy(void *param)
{
    (void)param;
    dash_overlay_menu_close();
    if (!browser_selected_path(active_browser, clip_path, sizeof(clip_path)))
        return;
    clip_mode = CLIP_COPY;
    clip_is_dir = active_browser->list[active_browser->selected].is_dir;
    browser_set_status("Copied. Open a folder and choose Paste.");
}

static void fm_move(void *param)
{
    char path[DASH_MAX_PATH];
    (void)param;
    dash_overlay_menu_close();
    if (!browser_selected_path(active_browser, path, sizeof(path)))
        return;
    if (dash_fs_is_drive_root(path) || dash_fs_protect_level(path) == DASH_FS_BLOCK)
    {
        fm_after_error("That item cannot be moved.");
        return;
    }
    strncpy(clip_path, path, sizeof(clip_path) - 1);
    clip_path[sizeof(clip_path) - 1] = '\0';
    clip_mode = CLIP_MOVE;
    clip_is_dir = active_browser->list[active_browser->selected].is_dir;
    browser_set_status("Ready to move. Open a folder and choose Paste.");
}

static void fm_rename(void *param)
{
    (void)param;
    dash_overlay_menu_close();
    if (!browser_selected_path(active_browser, pending_path, sizeof(pending_path)))
        return;
    if (dash_fs_is_drive_root(pending_path) || dash_fs_protect_level(pending_path) == DASH_FS_BLOCK)
    {
        fm_after_error("That item cannot be renamed.");
        return;
    }
    strncpy(name_buf, dash_fs_basename(pending_path), sizeof(name_buf) - 1);
    name_buf[sizeof(name_buf) - 1] = '\0';
    dash_keyboard_open(name_buf, sizeof(name_buf), DASH_KB_MODE_FULL, fm_rename_done);
}

static void fm_delete(void *param)
{
    (void)param;
    dash_overlay_menu_close();
    if (!browser_selected_path(active_browser, pending_path, sizeof(pending_path)))
        return;
    if (dash_fs_is_drive_root(pending_path))
    {
        fm_after_error("A drive cannot be deleted.");
        return;
    }
    fm_confirm_delete();
}

static void fm_new_folder(void *param)
{
    (void)param;
    dash_overlay_menu_close();
    if (active_browser == NULL || dash_fs_is_root(active_browser->cwd))
    {
        fm_after_error("Open a drive before creating a folder.");
        return;
    }
    name_buf[0] = '\0';
    dash_keyboard_open(name_buf, sizeof(name_buf), DASH_KB_MODE_FULL, fm_new_folder_done);
}

static void fm_paste_action(void *param)
{
    (void)param;
    dash_overlay_menu_close();
    fm_paste();
}

static overlay_menu_item_t fm_items[6];

static void browser_open_actions(dash_browser_info_t *dinfo)
{
    int count = 0;
    overlay_menu_config_t config;

    if (dash_overlay_menu_is_open())
    {
        dash_overlay_menu_close();
        return;
    }

    if (browser_has_selection(dinfo) && !dash_fs_is_root(dinfo->cwd))
    {
        fm_items[count++] = (overlay_menu_item_t){"Copy", LV_SYMBOL_FILE, fm_copy, NULL, NULL};
        fm_items[count++] = (overlay_menu_item_t){"Move", LV_SYMBOL_RIGHT, fm_move, NULL, NULL};
        fm_items[count++] = (overlay_menu_item_t){"Rename", LV_SYMBOL_SETTINGS, fm_rename, NULL, NULL};
        fm_items[count++] = (overlay_menu_item_t){"Delete", LV_SYMBOL_CLOSE, fm_delete, NULL, NULL};
    }
    fm_items[count++] = (overlay_menu_item_t){"New Folder", LV_SYMBOL_DIRECTORY, fm_new_folder, NULL, NULL};
    fm_items[count++] = (overlay_menu_item_t){"Paste", LV_SYMBOL_DOWNLOAD, fm_paste_action, NULL, NULL};

    config.eyebrow = "FILE MANAGER";
    config.title = browser_has_selection(dinfo) ? dinfo->list[dinfo->selected].item : dinfo->cwd;
    config.close_hint = "B " LV_SYMBOL_RIGHT " close";
    config.close_key = DASH_CONTEXT_PAGE;
    config.items = fm_items;
    config.item_count = count;
    dash_overlay_menu_open(&config);
}

/* ============================================================
 *  Key handler
 * ============================================================ */
static void browser_key_handler(lv_event_t *event)
{
    dash_browser_info_t *dinfo = lv_event_get_user_data(event);
    lv_key_t key = *((lv_key_t *)lv_event_get_param(event));

    if (key == LV_KEY_ESC || key == DASH_KEY_BACK)
    {
        browser_go_up(dinfo);
        return;
    }

    if (dinfo->manage && (key == DASH_KEY_X || key == DASH_CONTEXT_PAGE))
    {
        browser_open_actions(dinfo);
        return;
    }

    if (key == LV_KEY_DOWN)
    {
        if (dinfo->selected < dinfo->item_cnt - 1) dinfo->selected++;
        browser_update_selection(dinfo);
    }
    else if (key == LV_KEY_UP)
    {
        if (dinfo->selected > 0) dinfo->selected--;
        browser_update_selection(dinfo);
    }
    else if (key == 'L' || key == 'R')
    {
        int jump = (key == 'R') ? 10 : -10;
        if (dinfo->item_cnt > 0)
            dinfo->selected = LV_CLAMP(0, dinfo->selected + jump, dinfo->item_cnt - 1);
        browser_update_selection(dinfo);
    }
    else if (key == LV_KEY_ENTER)
    {
        char cwd[DASH_MAX_PATH];
        if (!browser_has_selection(dinfo))
            return;
        if (!dash_fs_join(cwd, sizeof(cwd), dinfo->cwd, dinfo->list[dinfo->selected].item))
            return;

        if (dinfo->cb && dinfo->cb(cwd)) return;

        if (dinfo->list[dinfo->selected].is_dir)
        {
            browser_item_selection_cb cb = dinfo->cb;
            bool manage = dinfo->manage;
            browser_close(dinfo);
            browser_open_internal(cwd, cb, manage, 0);
        }
    }
}

/* ============================================================
 *  Open
 * ============================================================ */
static void browser_open_internal(const char *path, browser_item_selection_cb cb, bool manage, int selected)
{
    int cnt = 0;
    int list_ok;
    dash_browser_info_t *dinfo = lv_mem_alloc(sizeof(dash_browser_info_t));
    lv_memset(dinfo, 0, sizeof(dash_browser_info_t));

    list_ok = list_dir(path, NULL, &cnt);
    if (!list_ok)
    {
        lv_mem_free(dinfo);
        return;
    }

    dinfo->item_cnt = cnt;
    dinfo->list = cnt ? lv_mem_alloc(cnt * sizeof(list_item_t)) : NULL;
    dinfo->row_objs = cnt ? lv_mem_alloc(cnt * sizeof(lv_obj_t *)) : NULL;
    dinfo->cwd = lv_strdup(path ? path : "");
    dinfo->cb = cb;
    dinfo->manage = manage;
    dinfo->selected = 0;
    if (cnt > 0)
    {
        list_dir(path, dinfo->list, &cnt);
        if (selected >= cnt) selected = cnt - 1;
        if (selected < 0) selected = 0;
        dinfo->selected = selected;
        dinfo->item_cnt = cnt;
    }

    lv_coord_t scr_w = lv_obj_get_width(lv_scr_act());
    lv_coord_t scr_h = lv_obj_get_height(lv_scr_act());

    /* Fullscreen overlay */
    dinfo->overlay = lv_obj_create(lv_scr_act());
    lv_obj_set_size(dinfo->overlay, scr_w, scr_h);
    lv_obj_set_style_bg_opa(dinfo->overlay, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(dinfo->overlay, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(dinfo->overlay, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(dinfo->overlay, 0, LV_PART_MAIN);
    lv_obj_clear_flag(dinfo->overlay, LV_OBJ_FLAG_SCROLLABLE);

    /* Scrim */
    lv_obj_t *scrim = lv_obj_create(dinfo->overlay);
    lv_obj_set_size(scrim, scr_w, scr_h);
    lv_obj_add_style(scrim, &overlay_scrim_style, LV_PART_MAIN);
    lv_obj_clear_flag(scrim, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    /* Panel (single column) */
    dinfo->panel = lv_obj_create(dinfo->overlay);
    lv_obj_set_pos(dinfo->panel, 40, 44);
    lv_obj_set_size(dinfo->panel, scr_w - 80, scr_h - 44 - 64);
    lv_obj_add_style(dinfo->panel, &panel_style, LV_PART_MAIN);
    lv_obj_set_style_pad_all(dinfo->panel, 26, LV_PART_MAIN);
    lv_obj_set_layout(dinfo->panel, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(dinfo->panel, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(dinfo->panel, 14, LV_PART_MAIN);

    /* Header */
    lv_obj_t *header = lv_obj_create(dinfo->panel);
    lv_obj_set_size(header, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(header, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(header, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(header, 0, LV_PART_MAIN);
    lv_obj_set_layout(header, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(header, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(header, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(header, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *header_left = lv_obj_create(header);
    lv_obj_set_size(header_left, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(header_left, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(header_left, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(header_left, 0, LV_PART_MAIN);
    lv_obj_set_layout(header_left, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(header_left, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(header_left, 4, LV_PART_MAIN);
    lv_obj_clear_flag(header_left, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *eyebrow = lv_label_create(header_left);
    lv_obj_add_style(eyebrow, &eyebrow_style, LV_PART_MAIN);
    lv_obj_set_style_text_color(eyebrow, EF_BLUE, LV_PART_MAIN);
    lv_label_set_text(eyebrow, manage ? "FILE MANAGER" : "BROWSER");

    lv_obj_t *title = lv_label_create(header_left);
    lv_obj_set_style_text_font(title, &dash_font_ui_24, LV_PART_MAIN);
    lv_label_set_text(title, manage ? "Files" : "Files & XBEs");

    /* Breadcrumb */
    dinfo->breadcrumb_label = lv_label_create(dinfo->panel);
    lv_obj_add_style(dinfo->breadcrumb_label, &mono_small_style, LV_PART_MAIN);
    lv_label_set_text_fmt(dinfo->breadcrumb_label, LV_SYMBOL_DIRECTORY " %s",
                          (dinfo->cwd && dinfo->cwd[0]) ? dinfo->cwd : "Drives");

    /* File list container (scrollable) */
    dinfo->file_list_container = lv_obj_create(dinfo->panel);
    lv_obj_set_size(dinfo->file_list_container, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_grow(dinfo->file_list_container, 1);
    lv_obj_set_style_bg_opa(dinfo->file_list_container, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(dinfo->file_list_container, 1, LV_PART_MAIN);
    lv_obj_set_style_border_color(dinfo->file_list_container, EF_FG, LV_PART_MAIN);
    lv_obj_set_style_border_opa(dinfo->file_list_container, 20, LV_PART_MAIN);
    lv_obj_set_style_radius(dinfo->file_list_container, 10, LV_PART_MAIN);
    lv_obj_set_style_clip_corner(dinfo->file_list_container, true, LV_PART_MAIN);
    lv_obj_set_style_pad_all(dinfo->file_list_container, 0, LV_PART_MAIN);
    lv_obj_set_layout(dinfo->file_list_container, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(dinfo->file_list_container, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(dinfo->file_list_container, 0, LV_PART_MAIN);

    /* Header row */
    lv_obj_t *hdr_row = lv_obj_create(dinfo->file_list_container);
    lv_obj_set_size(hdr_row, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_add_style(hdr_row, &file_header_row_style, LV_PART_MAIN);
    lv_obj_add_style(hdr_row, &file_row_style, LV_PART_MAIN);
    lv_obj_set_layout(hdr_row, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(hdr_row, LV_FLEX_FLOW_ROW);
    lv_obj_clear_flag(hdr_row, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *hdr_icon = lv_label_create(hdr_row);
    lv_obj_set_width(hdr_icon, 28);
    lv_label_set_text(hdr_icon, "");

    lv_obj_t *hdr_name = lv_label_create(hdr_row);
    lv_obj_set_flex_grow(hdr_name, 1);
    lv_label_set_text(hdr_name, "NAME");

    lv_obj_t *hdr_size = lv_label_create(hdr_row);
    lv_obj_set_width(hdr_size, 100);
    lv_label_set_text(hdr_size, "SIZE");

    /* File rows */
    for (int i = 0; i < dinfo->item_cnt; i++)
    {
        lv_obj_t *row = lv_obj_create(dinfo->file_list_container);
        lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_add_style(row, &file_row_style, LV_PART_MAIN);
        lv_obj_set_layout(row, LV_LAYOUT_FLEX);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t *icon = lv_label_create(row);
        lv_obj_set_width(icon, 28);
        lv_label_set_text(icon, dinfo->list[i].is_dir ? LV_SYMBOL_DIRECTORY : LV_SYMBOL_FILE);
        lv_obj_set_style_text_color(icon, EF_FG_MUTED, LV_PART_MAIN);

        lv_obj_t *name = lv_label_create(row);
        lv_obj_set_flex_grow(name, 1);
        lv_label_set_text(name, dinfo->list[i].item);
        lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_font(name, &dash_font_ui_14, LV_PART_MAIN);

        lv_obj_t *size = lv_label_create(row);
        lv_obj_set_width(size, 100);
        lv_label_set_text(size, dinfo->list[i].is_dir ? "-" : "");
        lv_obj_set_style_text_color(size, EF_FG_MUTED, LV_PART_MAIN);

        dinfo->row_objs[i] = row;
    }

    if (dinfo->item_cnt == 0)
    {
        lv_obj_t *empty = lv_label_create(dinfo->file_list_container);
        lv_obj_set_style_pad_all(empty, 12, LV_PART_MAIN);
        lv_label_set_text(empty, "Empty folder");
        lv_obj_set_style_text_color(empty, EF_FG_MUTED, LV_PART_MAIN);
    }

    browser_update_selection(dinfo);

    dinfo->status_label = lv_label_create(dinfo->panel);
    lv_obj_add_style(dinfo->status_label, &mono_small_style, LV_PART_MAIN);
    if (manage)
    {
        if (clip_mode == CLIP_COPY)
            lv_label_set_text_fmt(dinfo->status_label, "%d items  " LV_SYMBOL_DUMMY "  clipboard copy  " LV_SYMBOL_DUMMY "  X actions", dinfo->item_cnt);
        else if (clip_mode == CLIP_MOVE)
            lv_label_set_text_fmt(dinfo->status_label, "%d items  " LV_SYMBOL_DUMMY "  clipboard move  " LV_SYMBOL_DUMMY "  X actions", dinfo->item_cnt);
        else
            lv_label_set_text_fmt(dinfo->status_label, "%d items  " LV_SYMBOL_DUMMY "  A open  X actions  B up", dinfo->item_cnt);
    }
    else
    {
        lv_label_set_text_fmt(dinfo->status_label, "%d items " LV_SYMBOL_DUMMY " sorted by name", dinfo->item_cnt);
    }

    dash_anim_overlay_in(dinfo->panel, 300);

    lv_group_add_obj(lv_group_get_default(), dinfo->panel);
    lv_obj_add_event_cb(dinfo->panel, browser_key_handler, LV_EVENT_KEY, dinfo);
    dash_focus_change_depth(dinfo->panel);
    active_browser = dinfo;
    browser_manage_mode = manage;
}

void dash_browser_open(char *path, browser_item_selection_cb cb)
{
    browser_open_internal(path, cb, false, 0);
}

static void file_manager_launch_abort(lv_event_t *event)
{
    lv_mem_free(lv_event_get_user_data(event));
}

static void file_manager_launch(void *param)
{
    dash_launcher_go(param);
}

static bool file_manager_select_cb(const char *selected_path)
{
    char cb_text[DASH_MAX_PATH];
    if (dash_launcher_is_launchable(selected_path))
    {
        lv_snprintf(cb_text, DASH_MAX_PATH, "Launch \"%s\"", selected_path);
        char *t = lv_mem_alloc(DASH_MAX_PATH);
        strncpy(t, selected_path, DASH_MAX_PATH - 1);
        t[DASH_MAX_PATH - 1] = '\0';
        lv_obj_t *cb = confirmbox_open(cb_text, file_manager_launch, t);
        lv_obj_add_event_cb(cb, file_manager_launch_abort, LV_EVENT_DELETE, t);
    }
    return false;
}

void dash_file_manager_open(void)
{
    clip_mode = CLIP_NONE;
    clip_path[0] = '\0';
    browser_open_internal(DASH_ROOT_PATH, file_manager_select_cb, true, 0);
}

/* ============================================================
 *  Directory listing
 * ============================================================ */
static void list_sort(list_item_t *arr, int size)
{
    int i, j;
    list_item_t temp;

    for (i = 0; i < size - 1; i++)
    {
        for (j = 0; j < size - i - 1; j++)
        {
            char *path1 = arr[j].item;
            char *path2 = arr[j + 1].item;
            bool folder1 = arr[j].is_dir;
            bool folder2 = arr[j + 1].is_dir;
            if (!folder1 && folder2)
            {
                temp = arr[j]; arr[j] = arr[j + 1]; arr[j + 1] = temp;
            }
            else if (folder1 == folder2 && strcasecmp(path1, path2) > 0)
            {
                temp = arr[j]; arr[j] = arr[j + 1]; arr[j + 1] = temp;
            }
        }
    }
}

static int list_dir(const char *path, list_item_t *list, int *cnt)
{
    WIN32_FIND_DATA findData;
    HANDLE hFind;
    char searchPath[DASH_MAX_PATH];
    int i = 0;

    int capacity = *cnt;
    *cnt = 0;

#ifdef NXDK
    if (path == NULL || strcmp(path, DASH_ROOT_PATH) == 0)
    {
        static const char root_drives[][3] = {"C:", "D:", "E:", "F:", "G:", "R:", "S:",
                                              "V:", "W:", "A:", "B:", "P:", "Q:", "X:", "Y:", "Z:"};
        int _cnt = 0;
        for (int n = 0; n < DASH_ARRAY_SIZE(root_drives); n++)
        {
            if (!nxIsDriveMounted(root_drives[n][0]))
            {
                continue;
            }
            if (list != NULL)
            {
                if (_cnt >= capacity) break;
                list[_cnt].item = lv_strdup(root_drives[n]);
                list[_cnt].is_dir = 1;
            }
            _cnt++;
        }
        *cnt = _cnt;
        return 1;
    }
#endif

    if (path == NULL)
        path = DASH_ROOT_PATH;

    if (!dash_fs_join(searchPath, sizeof(searchPath), path, "*"))
        return 0;

    hFind = FindFirstFileA(searchPath, &findData);

    if (hFind == INVALID_HANDLE_VALUE)
    {
        /* Empty folders can fail FindFirstFile on some hosts. Treat a real
         * directory as an empty listing so the manager can still open it. */
        return dash_fs_is_dir(path) ? 1 : 0;
    }

    do
    {
        if (strcmp(findData.cFileName, ".") != 0 && strcmp(findData.cFileName, "..") != 0)
        {
            if (list != NULL)
            {
                if (i >= capacity) break;
                list[i].item = lv_strdup(findData.cFileName);
                list[i].is_dir = (findData.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0;
            }
            i++;
        }
    } while (FindNextFileA(hFind, &findData) != 0);

    if (list) list_sort(list, i);
    FindClose(hFind);
    *cnt = i;
    return 1;
}
