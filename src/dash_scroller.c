// SPDX-License-Identifier: MIT
// SPDX-FileCopyrightText: 2022 Ryzee119

#include "sodiumx.h"
#include "dash_fileops.h"
#include "dash_anim.h"
#include "dash_pill_data.h"
#include <src/misc/lv_lru.h>
#include <src/misc/lv_ll.h>

/* ============================================================
 *  State
 * ============================================================ */
static parse_handle_t *parsers[DASH_LIBRARY_PAGES];
static bool startup_select;
static lv_obj_t *rail_wrap;      /* rail viewport (clipped) */
static lv_obj_t *rail;           /* horizontal flex container, translated */
static int page_current;
static int selected_index;       /* index within current page (1-based, 0=null) */
static bool suppress_focus_anim; /* skip animated rail_update during page setup */
static lv_lru_t *thumbnail_cache;
static size_t thumbnail_cache_size = (10 * 1024 * 1024);

/* Indicator dots */
#define DASH_VIEW_RAIL 0
#define DASH_VIEW_GRID 1
#define DASH_VIEW_LIST 2
static lv_obj_t *dots_container;
#define MAX_DOTS 32

/* Empty page label — created once, shown/hidden as needed */
static lv_obj_t *empty_page_label;

/* Library title search. Empty query shows the full page. */
static char search_draft[DASH_SEARCH_QUERY_LEN];
static int search_page;
static lv_obj_t *search_status_label;

/* Pre-rendered tile shadows — assembled at runtime from 9-slice pieces */
static lv_img_dsc_t shadow_unfocused_img;
static lv_img_dsc_t shadow_focused_img;
static bool shadows_ready;

static void shadow_assemble(lv_img_dsc_t *out, const shadow_9slice_t *s,
                            int tile_w, int tile_h, uint8_t id)
{
    int abs_ox = s->ofs_x < 0 ? -s->ofs_x : s->ofs_x;
    int abs_oy = s->ofs_y < 0 ? -s->ofs_y : s->ofs_y;
    int img_w = tile_w + 2 * s->pad + abs_ox;
    int img_h = tile_h + 2 * s->pad + abs_oy;

    size_t buf_size = img_w * img_h * 4;
    uint8_t *buf = lv_mem_alloc(buf_size);
    if (!buf) return;
    lv_memset(buf, 0, buf_size);

    int cl = s->corner_l;
    int cr = s->corner_r;
    int ct = s->corner_top_h;
    int cb = s->corner_bot_h;
    int mid_w = img_w - cl - cr;
    int mid_h = img_h - ct - cb;

    #define BLIT(src_dsc, dx, dy) do { \
        const uint8_t *sd = (src_dsc)->data; \
        int sw = (src_dsc)->header.w, sh = (src_dsc)->header.h; \
        for (int _y = 0; _y < sh; _y++) { \
            int dst_row = (dy) + _y; \
            if (dst_row < 0 || dst_row >= img_h) continue; \
            for (int _x = 0; _x < sw; _x++) { \
                int dst_col = (dx) + _x; \
                if (dst_col < 0 || dst_col >= img_w) continue; \
                int si = (_y * sw + _x) * 4; \
                int di = (dst_row * img_w + dst_col) * 4; \
                buf[di] = sd[si]; buf[di+1] = sd[si+1]; \
                buf[di+2] = sd[si+2]; buf[di+3] = sd[si+3]; \
            } \
        } \
    } while(0)

    #define TILE_H_STRIP(src_dsc, dx, dy, w) do { \
        const uint8_t *sd = (src_dsc)->data; \
        int sh = (src_dsc)->header.h; \
        for (int _y = 0; _y < sh; _y++) { \
            int dst_row = (dy) + _y; \
            if (dst_row < 0 || dst_row >= img_h) continue; \
            int si = _y * 4; \
            for (int _x = 0; _x < (w); _x++) { \
                int di = (dst_row * img_w + (dx) + _x) * 4; \
                buf[di] = sd[si]; buf[di+1] = sd[si+1]; \
                buf[di+2] = sd[si+2]; buf[di+3] = sd[si+3]; \
            } \
        } \
    } while(0)

    #define TILE_V_STRIP(src_dsc, dx, dy, h) do { \
        const uint8_t *sd = (src_dsc)->data; \
        int sw = (src_dsc)->header.w; \
        for (int _y = 0; _y < (h); _y++) { \
            int dst_row = (dy) + _y; \
            if (dst_row < 0 || dst_row >= img_h) continue; \
            for (int _x = 0; _x < sw; _x++) { \
                int di = (dst_row * img_w + (dx) + _x) * 4; \
                buf[di] = sd[_x * 4]; buf[di+1] = sd[_x * 4 + 1]; \
                buf[di+2] = sd[_x * 4 + 2]; buf[di+3] = sd[_x * 4 + 3]; \
            } \
        } \
    } while(0)

    BLIT(s->tl, 0, 0);
    BLIT(s->tr, img_w - cr, 0);
    BLIT(s->bl, 0, img_h - cb);
    BLIT(s->br, img_w - cr, img_h - cb);

    if (mid_w > 0) {
        TILE_H_STRIP(s->t, cl, 0, mid_w);
        TILE_H_STRIP(s->b, cl, img_h - cb, mid_w);
    }
    if (mid_h > 0) {
        TILE_V_STRIP(s->l, 0, ct, mid_h);
        TILE_V_STRIP(s->r, img_w - cr, ct, mid_h);
    }

    if (mid_w > 0 && mid_h > 0) {
        const uint8_t *cd = s->c->data;
        for (int _y = 0; _y < mid_h; _y++) {
            int dst_row = ct + _y;
            for (int _x = 0; _x < mid_w; _x++) {
                int di = (dst_row * img_w + cl + _x) * 4;
                buf[di] = cd[0]; buf[di+1] = cd[1];
                buf[di+2] = cd[2]; buf[di+3] = cd[3];
            }
        }
    }

    #undef BLIT
    #undef TILE_H_STRIP
    #undef TILE_V_STRIP

    /* XGU texture cache fix: the cache hashes the first 64 bytes of image data.
     * All-zero (transparent) data produces key=0 which breaks caching.
     * Write unique values per shadow using id to differentiate. */
    for (int i = 0; i < 16 && i < img_w; i++)
        buf[i * 4 + 3] = (uint8_t)(i + 1 + id * 17);  /* unique alpha per shadow */

    out->header.always_zero = 0;
    out->header.w = img_w;
    out->header.h = img_h;
    out->header.cf = LV_IMG_CF_TRUE_COLOR_ALPHA;
    out->data_size = buf_size;
    out->data = buf;
}

static void shadows_init(void)
{
    if (shadows_ready) return;
    shadows_ready = true;
    shadow_assemble(&shadow_unfocused_img, &shadow_unfocused, DASH_TILE_W, DASH_TILE_H, 0);
    shadow_assemble(&shadow_focused_img, &shadow_focused, DASH_TILE_W, DASH_TILE_H, 1);
}

/* Zoom values (256 = 1.0x) */
/* Tile size scaling factors (percent of DASH_TILE_W/H) */
#define SIZE_PCT_DEFAULT   75
#define SIZE_PCT_ADJACENT  85
#define SIZE_PCT_SELECTED 100

#define OPA_DEFAULT    200  /* ~78% */
#define OPA_ADJACENT   235  /* ~92% */
#define OPA_SELECTED   255  /* 100% */
#define RAIL_ANIM_MS   550
#define ART_ZOOM_MS    700

typedef struct
{
    lv_obj_t *image_container;
} jpeg_ll_value_t;
static lv_ll_t jpeg_decomp_list;

/* ============================================================
 *  Tab ↔ page sync
 * ============================================================ */
/* Map TOML page name to tab index: Home=0, Recently Played=1, Apps=2, Files=3, System=4 */
static int tab_index_for_page(const char *page_title)
{
    if (strcmp(page_title, "Recent") == 0)       return 0;
    if (strcmp(page_title, "Favorites") == 0)    return 1;
    if (strcmp(page_title, "Applications") == 0)  return 3;
    if (strcmp(page_title, "Homebrew") == 0)      return 3;
    if (strcmp(page_title, "Apps") == 0)          return 3;
    return 2; /* "Games" and anything else → Games tab */
}

static void dash_scroller_sync_tab(void)
{
    if (parsers[page_current])
    {
        int tab = tab_index_for_page(parsers[page_current]->page_title);
        dash_set_tab(tab);
    }
}

/* ============================================================
 *  Slot-based positioning
 *  7 predefined screen positions. Slot 3 = center.
 *  Tiles animate into these slots based on their distance
 *  from the selected index. Slots beyond 0/6 are off-screen.
 * ============================================================ */
#define NUM_SLOTS 7
#define CENTER_SLOT 3

/* Slot X positions (left edge of tile) for 1280px screen.
 * Computed so slot 3 centers a DASH_TILE_W tile at screen center. */
static lv_coord_t slot_positions[NUM_SLOTS];
static bool slots_initialized = false;

static void slots_init(void)
{
    if (slots_initialized) return;
    lv_coord_t scr_w = lv_obj_get_width(lv_scr_act());
    lv_coord_t base_w = DASH_TILE_W;
    lv_coord_t gap = DASH_TILE_GAP;

    /* Center slot: tile centered on screen */
    lv_coord_t center_x = scr_w / 2 - base_w / 2;
    slot_positions[CENTER_SLOT] = center_x;

    /* Spread outward from center. Each slot is base_w + gap apart. */
    for (int i = 1; i <= CENTER_SLOT; i++)
    {
        slot_positions[CENTER_SLOT - i] = center_x - i * (base_w + gap);
        slot_positions[CENTER_SLOT + i] = center_x + i * (base_w + gap);
    }
    slots_initialized = true;
}

/* Get the target X position for a tile at `index` when `sel` is selected.
 * Returns the screen X for the tile's left edge. Off-screen tiles get
 * pushed further out to hide smoothly. */
static lv_coord_t tile_target_x(int index, int sel)
{
    int slot = CENTER_SLOT + (index - sel);

    if (slot < 0)
        return slot_positions[0] - (-slot) * (DASH_TILE_W + DASH_TILE_GAP);
    if (slot >= NUM_SLOTS)
        return slot_positions[NUM_SLOTS - 1] + (slot - NUM_SLOTS + 1) * (DASH_TILE_W + DASH_TILE_GAP);

    return slot_positions[slot];
}

/* Tile position/size animation callbacks */
static void _anim_width_cb(void *obj, int32_t val) { lv_obj_set_width((lv_obj_t *)obj, val); }
static void _anim_height_cb(void *obj, int32_t val) { lv_obj_set_height((lv_obj_t *)obj, val); }
static void _anim_tile_x_cb(void *obj, int32_t val) { lv_obj_set_x((lv_obj_t *)obj, val); }
static void _anim_tile_y_cb(void *obj, int32_t val) { lv_obj_set_y((lv_obj_t *)obj, val); }
static void _anim_art_zoom_cb(void *obj, int32_t val) { lv_img_set_zoom((lv_obj_t *)obj, (uint16_t)val); }

static void tile_set_focus_ring(lv_obj_t *tile, bool focused);

/* Apply position, size, opa, and focus ring to a tile based on its slot */
static void tile_apply_state(lv_obj_t *tile, int index, int sel, bool animate)
{
    int delta = (index > sel) ? (index - sel) : (sel - index);
    int size_pct, opa;

    if (delta == 0)      { size_pct = SIZE_PCT_SELECTED; opa = OPA_SELECTED; }
    else if (delta == 1) { size_pct = SIZE_PCT_ADJACENT; opa = OPA_ADJACENT; }
    else                 { size_pct = SIZE_PCT_DEFAULT;   opa = OPA_DEFAULT;  }

    lv_coord_t target_w = DASH_TILE_W * size_pct / 100;
    lv_coord_t target_h = DASH_TILE_H * size_pct / 100;

    /* Target X from slot system — position tile so its center aligns with slot center */
    lv_coord_t slot_x = tile_target_x(index, sel);
    lv_coord_t target_x = slot_x + (DASH_TILE_W - target_w) / 2;

    /* Vertical center in the rail viewport */
    lv_coord_t rail_h = rail_wrap ? lv_obj_get_height(rail_wrap) : DASH_TILE_H;
    lv_coord_t target_y = (rail_h - target_h) / 2;

    /* Animate boxart canvas zoom to match tile size */
    title_t *td = tile->user_data;
    if (td && td->jpg_info)
    {
        td->jpg_info->target_w = target_w;
        td->jpg_info->target_h = target_h;
        if (td->jpg_info->canvas) lv_obj_center(td->jpg_info->canvas);
    }
    uint16_t target_art_zoom = 256;
    if (td && td->jpg_info && td->jpg_info->canvas && td->jpg_info->w > 0)
    {
        uint16_t zoom_w = target_w * 256 / td->jpg_info->w;
        uint16_t zoom_h = target_h * 256 / td->jpg_info->h;
        target_art_zoom = LV_MIN(zoom_w, zoom_h);
    }

    if (animate)
    {
        /* Animate position */
        lv_anim_t ax;
        lv_anim_init(&ax);
        lv_anim_set_var(&ax, tile);
        lv_anim_set_values(&ax, lv_obj_get_x(tile), target_x);
        lv_anim_set_time(&ax, RAIL_ANIM_MS);
        lv_anim_set_exec_cb(&ax, _anim_tile_x_cb);
        lv_anim_set_path_cb(&ax, dash_anim_path_ease_rail);
        lv_anim_start(&ax);

        lv_anim_t ay;
        lv_anim_init(&ay);
        lv_anim_set_var(&ay, tile);
        lv_anim_set_values(&ay, lv_obj_get_y(tile), target_y);
        lv_anim_set_time(&ay, RAIL_ANIM_MS);
        lv_anim_set_exec_cb(&ay, _anim_tile_y_cb);
        lv_anim_set_path_cb(&ay, dash_anim_path_ease_rail);
        lv_anim_start(&ay);

        /* Animate size */
        lv_anim_t aw, ah;
        lv_anim_init(&aw);
        lv_anim_set_var(&aw, tile);
        lv_anim_set_values(&aw, lv_obj_get_width(tile), target_w);
        lv_anim_set_time(&aw, RAIL_ANIM_MS);
        lv_anim_set_exec_cb(&aw, _anim_width_cb);
        lv_anim_set_path_cb(&aw, dash_anim_path_ease_rail);
        lv_anim_start(&aw);

        lv_anim_init(&ah);
        lv_anim_set_var(&ah, tile);
        lv_anim_set_values(&ah, lv_obj_get_height(tile), target_h);
        lv_anim_set_time(&ah, RAIL_ANIM_MS);
        lv_anim_set_exec_cb(&ah, _anim_height_cb);
        lv_anim_set_path_cb(&ah, dash_anim_path_ease_rail);
        lv_anim_start(&ah);

        dash_anim_opa(tile, lv_obj_get_style_opa(tile, LV_PART_MAIN), opa, RAIL_ANIM_MS);

        /* Animate art zoom in sync with tile size */
        if (td && td->jpg_info && td->jpg_info->canvas)
        {
            lv_anim_t az;
            lv_anim_init(&az);
            lv_anim_set_var(&az, td->jpg_info->canvas);
            lv_anim_set_values(&az, lv_img_get_zoom(td->jpg_info->canvas), target_art_zoom);
            lv_anim_set_time(&az, RAIL_ANIM_MS);
            lv_anim_set_exec_cb(&az, _anim_art_zoom_cb);
            lv_anim_set_path_cb(&az, dash_anim_path_ease_rail);
            lv_anim_start(&az);
        }
    }
    else
    {
        /* Cancel in-flight animations so they don't overwrite snapped values */
        lv_anim_del(tile, NULL);
        if (td && td->jpg_info && td->jpg_info->canvas)
            lv_anim_del(td->jpg_info->canvas, NULL);

        lv_obj_set_pos(tile, target_x, target_y);
        lv_obj_set_size(tile, target_w, target_h);
        lv_obj_set_style_opa(tile, opa, LV_PART_MAIN);
        if (td && td->jpg_info && td->jpg_info->canvas)
        {
            lv_img_set_zoom(td->jpg_info->canvas, target_art_zoom);
        }
    }

    bool is_focused = (delta == 0);
    tile_set_focus_ring(tile, is_focused);

    /* Position and scale pre-rendered shadow behind tile.
     * lv_img zooms from center pivot, so we position center-on-center. */
    if (td && td->shadow_img)
    {
        const lv_img_dsc_t *src = is_focused ? &shadow_focused_img : &shadow_unfocused_img;
        int img_w = src->header.w;
        int img_h = src->header.h;
        uint16_t shd_zoom = (uint16_t)(size_pct * 256 / 100);

        lv_coord_t tile_cx = target_x + target_w / 2;
        lv_coord_t tile_cy = target_y + target_h / 2;
        lv_coord_t shd_x = tile_cx - img_w / 2;
        lv_coord_t shd_y = tile_cy - img_h / 2;

        lv_img_set_src(td->shadow_img, src);

        if (!is_focused) {
            lv_obj_add_flag(td->shadow_img, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_clear_flag(td->shadow_img, LV_OBJ_FLAG_HIDDEN);
        }

        if (animate)
        {
            lv_anim_t sx;
            lv_anim_init(&sx);
            lv_anim_set_var(&sx, td->shadow_img);
            lv_anim_set_values(&sx, lv_obj_get_x(td->shadow_img), shd_x);
            lv_anim_set_time(&sx, RAIL_ANIM_MS);
            lv_anim_set_exec_cb(&sx, _anim_tile_x_cb);
            lv_anim_set_path_cb(&sx, dash_anim_path_ease_rail);
            lv_anim_start(&sx);

            lv_anim_t sy;
            lv_anim_init(&sy);
            lv_anim_set_var(&sy, td->shadow_img);
            lv_anim_set_values(&sy, lv_obj_get_y(td->shadow_img), shd_y);
            lv_anim_set_time(&sy, RAIL_ANIM_MS);
            lv_anim_set_exec_cb(&sy, _anim_tile_y_cb);
            lv_anim_set_path_cb(&sy, dash_anim_path_ease_rail);
            lv_anim_start(&sy);

            lv_anim_t sz;
            lv_anim_init(&sz);
            lv_anim_set_var(&sz, td->shadow_img);
            lv_anim_set_values(&sz, lv_img_get_zoom(td->shadow_img), shd_zoom);
            lv_anim_set_time(&sz, RAIL_ANIM_MS);
            lv_anim_set_exec_cb(&sz, _anim_art_zoom_cb);
            lv_anim_set_path_cb(&sz, dash_anim_path_ease_rail);
            lv_anim_start(&sz);

            dash_anim_opa(td->shadow_img,
                          lv_obj_get_style_opa(td->shadow_img, LV_PART_MAIN),
                          opa, RAIL_ANIM_MS);
        }
        else
        {
            lv_anim_del(td->shadow_img, NULL);
            lv_obj_set_pos(td->shadow_img, shd_x, shd_y);
            lv_img_set_zoom(td->shadow_img, shd_zoom);
            lv_obj_set_style_opa(td->shadow_img, opa, LV_PART_MAIN);
        }
    }
}

/* ============================================================
 *  JPEG thumbnail pipeline (preserved from original)
 * ============================================================ */
static int library_view(void);
static void tile_fit_art(title_t *td);
static void tile_show_title(title_t *td, bool show);
static void cache_free(void *value);

/* The list node belongs to the decoder completion. Detach the tile before
 * cancelling so even a callback already waiting on the LVGL lock is safe. */
static void cancel_thumbnail(jpeg_ll_value_t *request)
{
    title_t *t = request->image_container->user_data;
    request->image_container = NULL;
    jpeg_decoder_abort(t->jpg_info->decomp_handle);
    t->jpg_info->decomp_handle = NULL;
}

static void jpg_decompression_complete_cb(void *img, void *mem, int w, int h, void *user_data)
{
    lvgl_getlock();
    jpeg_ll_value_t *request = user_data;
    lv_obj_t *tile = request->image_container;
    _lv_ll_remove(&jpeg_decomp_list, request);
    lv_mem_free(request);
    if (!tile)
    {
        free(mem);
        lvgl_removelock();
        return;
    }

    title_t *t = tile->user_data;
    jpg_info_t *info = t->jpg_info;
    info->decomp_handle = NULL;
    if (!img || !mem || w <= 0 || h <= 0)
    {
        free(mem);
        info->failed = true;
        tile_show_title(t, true);
        lvgl_removelock();
        return;
    }

    info->mem = mem;
    info->image = img;
    info->w = w;
    info->h = h;
    info->canvas = lv_canvas_create(tile);
    lv_img_cf_t cf = LV_IMG_CF_TRUE_COLOR;
    if (DASH_JPEG_BPP * 8 != LV_COLOR_DEPTH)
        cf = DASH_JPEG_BPP == 2 ? LV_IMG_CF_RGB565 : LV_IMG_CF_RGBA8888;
    lv_canvas_set_buffer(info->canvas, img, w, h, cf);
    lv_img_set_size_mode(info->canvas, LV_IMG_SIZE_MODE_REAL);
    lv_obj_move_to_index(info->canvas, 0);
    tile_fit_art(t);
    tile_show_title(t, library_view() == DASH_VIEW_LIST);

    if (lv_lru_set(thumbnail_cache, &tile, sizeof(tile), t, (size_t)w * h * DASH_JPEG_BPP) != LV_LRU_OK)
    {
        cache_free(t);
        info->failed = true;
    }
    dash_perf_set_thumb_cache(0, thumbnail_cache->total_memory - thumbnail_cache->free_memory);
    lvgl_removelock();
}

static void request_thumbnail(lv_obj_t *tile)
{
    title_t *t = tile->user_data;
    jpg_info_t *info = t->jpg_info;
    if (!info || info->failed || info->decomp_handle) return;
    if (info->mem)
    {
        void *value;
        lv_lru_get(thumbnail_cache, &tile, sizeof(tile), &value);
        return;
    }
    jpeg_ll_value_t *request = _lv_ll_ins_tail(&jpeg_decomp_list);
    if (!request) return;
    request->image_container = tile;
    info->decomp_handle = jpeg_decoder_queue(info->thumb_path, jpg_decompression_complete_cb, request);
    if (!info->decomp_handle)
    {
        _lv_ll_remove(&jpeg_decomp_list, request);
        lv_mem_free(request);
    }
}

static void update_thumbnail_callback(lv_event_t *event)
{
    request_thumbnail(lv_event_get_target(event));
}

/* ============================================================
 *  Selection / navigation callbacks
 * ============================================================ */
static int get_launch_path_callback(void *param, int argc, char **argv, char **azColName)
{
    (void)param; (void)azColName; (void)argc;
    assert(argc == 1);
    if (argv[0] && strlen(argv[0]) < DASH_MAX_PATH) strcpy(dash_launch_path, argv[0]);
    return 0;
}

static bool lookup_launch_path(int id)
{
    char cmd[SQL_MAX_COMMAND_LEN];
    dash_launch_path[0] = '\0';
    if (id < 0) return false;
    lv_snprintf(cmd, sizeof(cmd), SQL_TITLE_GET_LAUNCH_PATH, id);
    db_command_with_callback(cmd, get_launch_path_callback, NULL);
    return dash_launch_path[0] != '\0';
}

static int parental_pending_db = -1;
static char parental_pending_path[DASH_MAX_PATH];

static void launch_library_title(const char *path, int db_id)
{
    char cmd[SQL_MAX_COMMAND_LEN];
    char time_str[20];
    /* A network rescan can reuse a row ID while a copy is in flight. */
    if (path != dash_launch_path &&
        (!lookup_launch_path(db_id) || strcmp(path, dash_launch_path)))
        return;
    platform_get_iso8601_time(time_str);
    lv_snprintf(cmd, sizeof(cmd), SQL_TITLE_SET_LAST_LAUNCH_DATETIME, time_str, db_id);
    db_command_with_callback(cmd, NULL, NULL);
    dash_music_stop();
    lv_set_quit(LV_QUIT_OTHER);
}

static void launch_authorized(int db_id)
{
    if (dash_smb_is_cache_path(dash_launch_path))
        dash_smb_launch(dash_launch_path, db_id, launch_library_title);
    else if (dash_launcher_is_launchable(dash_launch_path))
        launch_library_title(dash_launch_path, db_id);
}

static void dash_scroller_launch_unlocked(void)
{
    int db_id = parental_pending_db;
    parental_pending_db = -1;
    if (lookup_launch_path(db_id) && !strcmp(dash_launch_path, parental_pending_path))
        launch_authorized(db_id);
}

/* Fetch developer/year for the meta subtitle */
static char meta_sub_buf[256];
static int meta_info_callback(void *param, int argc, char **argv, char **azColName)
{
    (void)param; (void)azColName;
    /* SELECT * returns all columns — find developer and release_date by name */
    const char *developer = NULL;
    const char *release_date = NULL;
    for (int i = 0; i < argc; i++)
    {
        if (strcmp(azColName[i], SQL_TITLE_DEVELOPER) == 0 && argv[i])
            developer = argv[i];
        if (strcmp(azColName[i], SQL_TITLE_RELEASE_DATE) == 0 && argv[i])
            release_date = argv[i];
    }
    /* Build "Developer · Year · Genre · Size" string */
    const char *genre = NULL;
    for (int i = 0; i < argc; i++)
    {
        if (strcmp(azColName[i], "page") == 0 && argv[i])
            genre = argv[i];
    }
    char year[5] = "";
    if (release_date && strlen(release_date) >= 4)
    {
        strncpy(year, release_date, 4);
        year[4] = '\0';
    }
    int cursor = 0;
    meta_sub_buf[0] = '\0';
    if (developer && strlen(developer) > 0)
        cursor += lv_snprintf(meta_sub_buf + cursor, sizeof(meta_sub_buf) - cursor, "%s", developer);
    if (strlen(year) > 0)
        cursor += lv_snprintf(meta_sub_buf + cursor, sizeof(meta_sub_buf) - cursor, "%s%s",
                              cursor > 0 ? " \xC2\xB7 " : "", year);
    if (genre && strlen(genre) > 0 && strcmp(genre, "__RECENT__") != 0)
        cursor += lv_snprintf(meta_sub_buf + cursor, sizeof(meta_sub_buf) - cursor, "%s%s",
                              cursor > 0 ? " \xC2\xB7 " : "", genre);
    return 0;
}

/* "NOW FOCUSED" badge — created once, moved between tiles */
static lv_obj_t *focus_badge;

static void ensure_focus_badge(lv_obj_t *tile)
{
    if (!focus_badge)
    {
        focus_badge = lv_obj_create(tile);
        lv_obj_set_size(focus_badge, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_color(focus_badge, lv_color_black(), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(focus_badge, 140, LV_PART_MAIN); /* 55% */
        lv_obj_set_style_radius(focus_badge, 6, LV_PART_MAIN);
        lv_obj_set_style_pad_left(focus_badge, 8, LV_PART_MAIN);
        lv_obj_set_style_pad_right(focus_badge, 8, LV_PART_MAIN);
        lv_obj_set_style_pad_top(focus_badge, 4, LV_PART_MAIN);
        lv_obj_set_style_pad_bottom(focus_badge, 4, LV_PART_MAIN);
        lv_obj_set_style_border_width(focus_badge, 0, LV_PART_MAIN);
        lv_obj_clear_flag(focus_badge, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        lv_obj_align(focus_badge, LV_ALIGN_TOP_LEFT, 10, 10);

        lv_obj_t *lbl = lv_label_create(focus_badge);
        lv_label_set_text(lbl, "NOW FOCUSED");
        lv_obj_set_style_text_font(lbl, &dash_font_ui_10, LV_PART_MAIN);
        lv_obj_set_style_text_color(lbl, EF_FG, LV_PART_MAIN);
        lv_obj_set_style_text_letter_space(lbl, 1, LV_PART_MAIN);
    }
    else
    {
        /* Re-parent the badge to the new tile */
        lv_obj_set_parent(focus_badge, tile);
        lv_obj_align(focus_badge, LV_ALIGN_TOP_LEFT, 10, 10);
    }
}

static int prev_dot_sel = -1;

static void update_indicator_dots(int sel, int total)
{
    if (!dots_container) return;

    int dot_total = (total > MAX_DOTS) ? MAX_DOTS : total;

    /* Clamp sel to dot range — when more items than dots, the bar
     * maps proportionally across the dot strip. */
    int dot_sel = (total > MAX_DOTS) ? (sel * (MAX_DOTS - 1) / (total - 1)) : sel;
    if (dot_sel >= dot_total) dot_sel = dot_total - 1;
    if (dot_sel < 0) dot_sel = 0;

    /* Rebuild dots if count changed */
    int existing = lv_obj_get_child_cnt(dots_container);
    if (existing != dot_total)
    {
        lv_obj_clean(dots_container);
        for (int i = 0; i < dot_total; i++)
        {
            lv_obj_t *dot = lv_img_create(dots_container);
            lv_img_set_src(dot, (i == dot_sel) ? &pill_dot_bar : &pill_dot_inactive);
        }
        prev_dot_sel = dot_sel;
        return;
    }

    /* Only update the old and new dot — O(1) instead of O(n) */
    if (dot_sel != prev_dot_sel)
    {
        int dot_cnt = (int)lv_obj_get_child_cnt(dots_container);
        if (prev_dot_sel >= 0 && prev_dot_sel < dot_cnt)
            lv_img_set_src(lv_obj_get_child(dots_container, prev_dot_sel), &pill_dot_inactive);
        if (dot_sel >= 0 && dot_sel < dot_cnt)
            lv_img_set_src(lv_obj_get_child(dots_container, dot_sel), &pill_dot_bar);
        prev_dot_sel = dot_sel;
    }
}


static int library_view(void)
{
    int view = dash_settings.library_view;
    if (view < DASH_VIEW_RAIL || view > DASH_VIEW_LIST)
        return DASH_VIEW_RAIL;
    return view;
}

static int grid_columns(void)
{
    return (lv_obj_get_width(lv_scr_act()) <= 640) ? 4 : 6;
}

static void tile_set_focus_ring(lv_obj_t *tile, bool focused)
{
    bool was_focused = (lv_obj_get_style_border_width(tile, LV_PART_MAIN) == 3);
    if (focused == was_focused &&
        (!focused || lv_obj_get_style_border_color(tile, LV_PART_MAIN).full == dash_accent_color.full))
        return;
    if (focused)
    {
        lv_obj_set_style_bg_color(tile, dash_accent_color, LV_PART_MAIN);
        lv_obj_set_style_border_width(tile, 3, LV_PART_MAIN);
        lv_obj_set_style_border_color(tile, dash_accent_color, LV_PART_MAIN);
        lv_obj_set_style_border_opa(tile, LV_OPA_COVER, LV_PART_MAIN);
    }
    else
    {
        lv_obj_set_style_bg_color(tile, EF_BG2, LV_PART_MAIN);
        lv_obj_set_style_border_width(tile, 1, LV_PART_MAIN);
        lv_obj_set_style_border_color(tile, EF_FG, LV_PART_MAIN);
        lv_obj_set_style_border_opa(tile, 51, LV_PART_MAIN);
    }
}

static void tile_fit_art(title_t *td)
{
    jpg_info_t *info = td->jpg_info;
    if (!info || !info->canvas || info->w <= 0 || info->h <= 0 ||
        info->target_w <= 0 || info->target_h <= 0) return;
    int zoom_w = info->target_w * 256 / info->w;
    int zoom_h = info->target_h * 256 / info->h;
    lv_img_set_zoom(info->canvas, LV_CLAMP(1, LV_MIN(zoom_w, zoom_h), UINT16_MAX));
    if (library_view() == DASH_VIEW_LIST)
        lv_obj_align(info->canvas, LV_ALIGN_LEFT_MID, 0, 0);
    else
        lv_obj_center(info->canvas);
}

static void tile_show_title(title_t *td, bool show)
{
    if (!td || !td->title_lbl)
        return;
    if (show)
        lv_obj_clear_flag(td->title_lbl, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(td->title_lbl, LV_OBJ_FLAG_HIDDEN);
}

/* Place tiles for grid or list. Rail layout stays in tile_apply_state. */
static void library_layout_focus(bool animate)
{
    (void)animate;
    if (!rail || !rail_wrap) return;
    int child_cnt = (int)lv_obj_get_child_cnt(rail);
    if (child_cnt <= 1) return;

    int last = child_cnt - 1;
    selected_index = LV_CLAMP(1, selected_index, last);
    int view = library_view();
    lv_coord_t wrap_w = lv_obj_get_width(rail_wrap);
    lv_coord_t wrap_h = lv_obj_get_height(rail_wrap);
    int cols = grid_columns();
    lv_coord_t gap = 12;
    lv_coord_t tile_w, tile_h, row_h;
    int scroll = 0;

    if (view == DASH_VIEW_GRID)
    {
        tile_w = (wrap_w - gap * (cols + 1)) / cols;
        tile_h = tile_w * 4 / 3;
        row_h = tile_h + gap;
        int row = (selected_index - 1) / cols;
        int visible_rows = LV_MAX(1, wrap_h / row_h);
        int first_row = row - visible_rows / 2;
        if (first_row < 0) first_row = 0;
        scroll = first_row * row_h;
    }
    else
    {
        tile_w = wrap_w - 40;
        tile_h = (wrap_h <= 360) ? 52 : 64;
        row_h = tile_h + 8;
        int visible = LV_MAX(1, wrap_h / row_h);
        int first = (selected_index - 1) - visible / 2;
        if (first < 0) first = 0;
        scroll = first * row_h;
    }

    for (int i = 1; i < child_cnt; i++)
    {
        lv_obj_t *tile = lv_obj_get_child(rail, i);
        title_t *td = tile ? tile->user_data : NULL;
        bool focused = (i == selected_index);
        lv_coord_t x, y, w, h;

        lv_anim_del(tile, NULL);
        if (td && td->jpg_info && td->jpg_info->canvas)
            lv_anim_del(td->jpg_info->canvas, NULL);

        if (view == DASH_VIEW_GRID)
        {
            int idx = i - 1;
            int r = idx / cols;
            int c = idx % cols;
            w = tile_w;
            h = tile_h;
            x = gap + c * (tile_w + gap);
            y = gap + r * row_h - scroll;
            if (td && td->title_lbl)
            {
                lv_obj_set_width(td->title_lbl, w - 20);
                lv_obj_align(td->title_lbl, LV_ALIGN_BOTTOM_LEFT, 10, -10);
            }
            tile_show_title(td, td && (!td->jpg_info || !td->jpg_info->canvas));
        }
        else
        {
            w = tile_w;
            h = tile_h;
            x = 20;
            y = 8 + (i - 1) * row_h - scroll;
            tile_show_title(td, true);
            if (td && td->title_lbl)
            {
                lv_obj_set_width(td->title_lbl, w - h - 24);
                lv_obj_align(td->title_lbl, LV_ALIGN_LEFT_MID, h + 12, 0);
            }
        }

        lv_obj_set_pos(tile, x, y);
        lv_obj_set_size(tile, w, h);
        lv_obj_set_style_opa(tile, focused ? LV_OPA_COVER : OPA_DEFAULT, LV_PART_MAIN);
        tile_set_focus_ring(tile, focused);
        if (td && td->jpg_info)
        {
            td->jpg_info->target_w = (view == DASH_VIEW_LIST) ? h : w;
            td->jpg_info->target_h = h;
            tile_fit_art(td);
        }
        if (td && td->shadow_img)
            lv_obj_add_flag(td->shadow_img, LV_OBJ_FLAG_HIDDEN);
        if (y + h < 0 || y > wrap_h)
            lv_obj_add_flag(tile, LV_OBJ_FLAG_HIDDEN);
        else
            lv_obj_clear_flag(tile, LV_OBJ_FLAG_HIDDEN);
    }

    if (dots_container)
        lv_obj_add_flag(dots_container, LV_OBJ_FLAG_HIDDEN);
}

static void rail_update_focus(bool animate)
{
    if (!rail) return;
    int child_cnt = lv_obj_get_child_cnt(rail);
    if (child_cnt <= 1)
    {
        dash_update_meta("", "");
        dash_update_hero_counter(0, 0);
        dash_backdrop_update(NULL);
        dash_music_stop();
        if (dots_container) lv_obj_add_flag(dots_container, LV_OBJ_FLAG_HIDDEN);
        return;
    }

    if (library_view() != DASH_VIEW_RAIL)
    {
        library_layout_focus(animate);
        lv_obj_t *focus_tile = lv_obj_get_child(rail, selected_index);
        if (focus_tile)
        {
            title_t *t = focus_tile->user_data;
            if (t && !t->meta_cached && t->db_id >= 0)
            {
                meta_sub_buf[0] = '\0';
                char cmd[SQL_MAX_COMMAND_LEN];
                lv_snprintf(cmd, sizeof(cmd), SQL_TITLE_GET_BY_ID, t->db_id);
                db_command_with_callback(cmd, meta_info_callback, NULL);
                strncpy(t->meta_subtitle, meta_sub_buf, sizeof(t->meta_subtitle) - 1);
                t->meta_subtitle[sizeof(t->meta_subtitle) - 1] = '\0';
                t->meta_cached = true;
            }
            if (t)
            {
                dash_update_meta(t->title, t->meta_subtitle);
                dash_update_hero_counter(selected_index - 1, child_cnt - 1);
                if (t->jpg_info && t->jpg_info->thumb_path)
                    dash_backdrop_update(t->jpg_info->thumb_path);
                else
                    dash_backdrop_update(NULL);
                dash_music_focus_title(t->db_id);
            }
        }
        return;
    }

    if (dots_container)
        lv_obj_clear_flag(dots_container, LV_OBJ_FLAG_HIDDEN);

    for (int i = 1; i < child_cnt; i++)
    {
        lv_obj_t *tile = lv_obj_get_child(rail, i);
        title_t *td = tile ? tile->user_data : NULL;
        lv_obj_clear_flag(tile, LV_OBJ_FLAG_HIDDEN);
        if (td && td->title_lbl)
        {
            lv_obj_set_width(td->title_lbl, DASH_TILE_W - 28);
            lv_obj_align(td->title_lbl, LV_ALIGN_BOTTOM_LEFT, 14, -12);
            if (td->jpg_info && td->jpg_info->canvas)
                lv_obj_add_flag(td->title_lbl, LV_OBJ_FLAG_HIDDEN);
            else
                lv_obj_clear_flag(td->title_lbl, LV_OBJ_FLAG_HIDDEN);
        }
    }

    slots_init();

    /* Clamp selected_index */
    int last = child_cnt - 1;
    selected_index = LV_CLAMP(1, selected_index, last);

    dash_printf(LEVEL_TRACE, "[RAIL] update_focus: sel=%d/%d\n", selected_index, last);

    /* Position each tile into its slot.
     * ±4: animate smoothly (covers all visible tiles on screen)
     * rest: snap position/size instantly (no animation overhead) */
    for (int i = 1; i < child_cnt; i++)
    {
        int delta = (i > selected_index) ? (i - selected_index) : (selected_index - i);
        bool tile_animate = animate && (delta <= 4);
        lv_obj_t *tile = lv_obj_get_child(rail, i);
        tile_apply_state(tile, i, selected_index, tile_animate);
    }

    /* Update meta, badge, backdrop */
    lv_obj_t *focus_tile = lv_obj_get_child(rail, selected_index);
    if (focus_tile)
    {
        title_t *t = focus_tile->user_data;

        /* Fetch developer/year from DB — cached after first lookup */
        if (!t->meta_cached && t->db_id >= 0)
        {
            meta_sub_buf[0] = '\0';
            char cmd[SQL_MAX_COMMAND_LEN];
            lv_snprintf(cmd, sizeof(cmd), SQL_TITLE_GET_BY_ID, t->db_id);
            db_command_with_callback(cmd, meta_info_callback, NULL);
            strncpy(t->meta_subtitle, meta_sub_buf, sizeof(t->meta_subtitle) - 1);
            t->meta_subtitle[sizeof(t->meta_subtitle) - 1] = '\0';
            t->meta_cached = true;
        }
        dash_update_meta(t->title, t->meta_subtitle);
        dash_update_hero_counter(selected_index - 1, child_cnt - 1);

        /* "NOW FOCUSED" badge disabled */

        /* Update backdrop with fanart (or fallback to poster, or color wash) */
        if (t->jpg_info && t->jpg_info->thumb_path)
        {
            dash_backdrop_update(t->jpg_info->thumb_path);
        }
        else
        {
            dash_backdrop_update(NULL);
        }
        dash_music_focus_title(t->db_id);
    }

    /* Update indicator dots */
    update_indicator_dots(selected_index - 1, child_cnt - 1);
}

static void item_selection_callback(lv_event_t *event)
{
    lv_event_code_t e = lv_event_get_code(event);
    lv_obj_t *item_container = lv_event_get_target(event);
    title_t *t = item_container->user_data;

    if (e == LV_EVENT_FOCUSED)
    {
        /* Ignore focus events from LVGL group cycling during tab nav —
         * these corrupt selected_index as LVGL walks through all tiles. */
        if (suppress_focus_anim)
        {
            suppress_focus_anim = false;
            return;
        }
        if (dash_tab_nav_is_active() || dash_focus_in_menu() ||
            lv_obj_get_parent(item_container) != rail || !t->rail_index)
            return;

        /* O(1) index lookup via cached rail_index */
        selected_index = t->rail_index;
        rail_update_focus(true);
    }
    else if (e == LV_EVENT_KEY)
    {
        lv_key_t key = *((lv_key_t *)lv_event_get_param(event));
        int child_cnt = lv_obj_get_child_cnt(rail);
        int last = child_cnt - 1;
        startup_select = false;
        if (parsers[page_current]->loading &&
            (key == LV_KEY_ENTER || key == DASH_KEY_BACK || key == DASH_CONTEXT_PAGE || key == DASH_INFO_PAGE))
            return;

        if (key == LV_KEY_RIGHT)
        {
            if (library_view() == DASH_VIEW_LIST)
                return;
            if (selected_index < last) selected_index++;
        }
        else if (key == LV_KEY_LEFT)
        {
            if (library_view() == DASH_VIEW_LIST)
                return;
            if (selected_index > 1) selected_index--;
        }
        else if (key == LV_KEY_DOWN)
        {
            int view = library_view();
            if (view == DASH_VIEW_GRID)
            {
                int next = selected_index + grid_columns();
                if (next <= last) selected_index = next;
            }
            else if (view == DASH_VIEW_LIST)
            {
                if (selected_index < last) selected_index++;
            }
            else
            {
                return;
            }
        }
        else if (key == 'L' || key == 'R')
        {
            /* Fast scroll: jump by 6 tiles (LT/RT triggers) */
            int jump = (key == 'R') ? 6 : -6;
            if (library_view() == DASH_VIEW_GRID)
                jump *= grid_columns();
            selected_index = LV_CLAMP(1, selected_index + jump, last);
        }
        else if (key == DASH_PREV_PAGE || key == DASH_NEXT_PAGE)
        {
            /* Page switching (LB/RB) — cycle through TOML pages directly */
            int page_count = dash_scroller_get_page_count();
            page_current += (key == DASH_NEXT_PAGE) ? 1 : -1;
            if (page_current < 0) page_current = page_count - 1;
            if (page_current >= page_count) page_current = 0;

            dash_printf(LEVEL_TRACE, "[NAV] Page switch: page_current=%d page_count=%d page='%s'\n",
                        page_current, page_count,
                        parsers[page_current] ? parsers[page_current]->page_title : "NULL");

            selected_index = 1; /* reset selection when switching pages */
            dash_scroller_set_page();
            dash_scroller_sync_tab();
            return;
        }
        else if (key == DASH_INFO_PAGE && selected_index > 0)
        {
            dash_synop_open(t->db_id);
            return;
        }
        else if (key == DASH_CONTEXT_PAGE && selected_index > 0)
        {
            dash_context_menu_open(t->db_id);
            return;
        }
        else if (key == DASH_KEY_BACK && selected_index > 0)
        {
            if (!lookup_launch_path(t->db_id)) return;
            dash_favorites_toggle(dash_launch_path);
            dash_scroller_reload_page("Favorites");
            if (parsers[page_current] && strcmp(parsers[page_current]->page_title, "Favorites") != 0)
                dash_scroller_reload_page(parsers[page_current]->page_title);
            return;
        }
        else if (key == DASH_SETTINGS_PAGE)
        {
            dash_mainmenu_open();
            return;
        }
        else if (key == LV_KEY_ENTER && selected_index > 0)
        {
            if (!lookup_launch_path(t->db_id)) return;
            if (dash_parental_is_locked(dash_launch_path) &&
                !dash_parental_consume_launch_pass())
            {
                parental_pending_db = t->db_id;
                strcpy(parental_pending_path, dash_launch_path);
                dash_parental_challenge(dash_scroller_launch_unlocked);
                return;
            }
            launch_authorized(t->db_id);
            return;
        }
        else if (key == LV_KEY_UP)
        {
            int view = library_view();
            if (view == DASH_VIEW_GRID)
            {
                int prev = selected_index - grid_columns();
                if (prev >= 1)
                {
                    selected_index = prev;
                }
                else
                {
                    dash_tab_bar_enter_nav(page_current);
                    return;
                }
            }
            else if (view == DASH_VIEW_LIST && selected_index > 1)
            {
                selected_index--;
            }
            else
            {
                dash_tab_bar_enter_nav(page_current);
                return;
            }
        }
        else if (key == LV_KEY_ESC)
        {
            /* B clears an active title search and restores the full page. */
            dash_scroller_search_clear();
            return;
        }
        else
        {
            return;
        }

        /* Move focus to the new selected tile.
         * dash_focus_change triggers LV_EVENT_FOCUSED which calls rail_update_focus(true). */
        lv_obj_t *new_tile = lv_obj_get_child(rail, selected_index);
        if (new_tile && lv_obj_is_valid(new_tile))
        {
            dash_focus_change(new_tile);
        }

        /* Pre-load thumbnails around selection */
        for (int i = LV_MAX(1, selected_index - 3); i <= LV_MIN(last, selected_index + 3); i++)
        {
            lv_obj_t *tile = lv_obj_get_child(rail, i);
            if (tile)
            {
                title_t *tt = tile->user_data;
                if (tt->jpg_info)
                {
                    tt->jpg_info->prevent_abort = true;
                    request_thumbnail(tile);
                }
            }
        }
    }
}

static char dash_ascii_tolower(char c)
{
    if (c >= 'A' && c <= 'Z')
        return (char)(c - 'A' + 'a');
    return c;
}

static bool dash_title_matches_search(const char *title, const char *search_query)
{
    if (search_query[0] == '\0')
        return true;
    if (title == NULL)
        return false;

    for (const char *hay = title; *hay; hay++)
    {
        const char *a = hay;
        const char *b = search_query;
        while (*a && *b && dash_ascii_tolower(*a) == dash_ascii_tolower(*b))
        {
            a++;
            b++;
        }
        if (*b == '\0')
            return true;
    }
    return false;
}

static void dash_scroller_search_update_status(void)
{
    if (search_status_label == NULL || !parsers[page_current])
        return;
    const char *search_query = parsers[page_current]->search;
    if (search_query[0])
    {
        lv_label_set_text_fmt(search_status_label, "Search: %s", search_query);
        lv_obj_clear_flag(search_status_label, LV_OBJ_FLAG_HIDDEN);
    }
    else
    {
        lv_obj_add_flag(search_status_label, LV_OBJ_FLAG_HIDDEN);
    }
}

static void dash_scroller_show_empty(void)
{
    if (rail_wrap == NULL)
        return;
    if (!empty_page_label)
    {
        empty_page_label = lv_label_create(rail_wrap);
        lv_obj_set_style_text_font(empty_page_label, &dash_font_ui_16, LV_PART_MAIN);
        lv_obj_set_style_text_color(empty_page_label, EF_FG_MUTED, LV_PART_MAIN);
        lv_obj_center(empty_page_label);
    }
    const char *search_query = parsers[page_current]->search;
    if (search_query[0])
        lv_label_set_text_fmt(empty_page_label, "No matches for \"%s\"", search_query);
    else if (!strcmp(parsers[page_current]->page_title, "Network") &&
             !parsers[page_current]->loading && dash_smb_status()[0])
        lv_label_set_text(empty_page_label, dash_smb_status());
    else if (parsers[page_current])
        lv_label_set_text_fmt(empty_page_label, "No content in %s", parsers[page_current]->page_title);
    else
        lv_label_set_text(empty_page_label, "No content");
    lv_obj_clear_flag(empty_page_label, LV_OBJ_FLAG_HIDDEN);
}

static void dash_scroller_search_confirmed(void)
{
    if (search_page < 0 || search_page >= dash_scroller_get_page_count()) return;
    parse_handle_t *p = parsers[search_page];
    char *start = search_draft;
    while (*start == ' ') ++start;
    size_t len = strlen(start);
    while (len && start[len - 1] == ' ') --len;
    memcpy(p->search, start, len);
    p->search[len] = '\0';
    if (search_page == page_current)
    {
        selected_index = 1;
        dash_scroller_search_update_status();
    }
    dash_scroller_reload_page(p->page_title);
}

void dash_scroller_search_open(void)
{
    if (!parsers[page_current] || dash_keyboard_is_open()) return;
    search_page = page_current;
    strcpy(search_draft, parsers[page_current]->search);
    dash_keyboard_open(search_draft, sizeof(search_draft), DASH_KB_MODE_FULL,
                       dash_scroller_search_confirmed);
}

void dash_scroller_search_clear(void)
{
    if (!dash_scroller_search_active()) return;
    parsers[page_current]->search[0] = '\0';
    dash_scroller_search_update_status();
    dash_scroller_reload_page(parsers[page_current]->page_title);
}

bool dash_scroller_search_active(void)
{
    return parsers[page_current] && parsers[page_current]->search[0];
}

static void item_deletion_callback(lv_event_t *event)
{
    lv_obj_t *item_container = lv_event_get_target(event);
    title_t *t = item_container->user_data;
    if (t->jpg_info)
    {
        for (jpeg_ll_value_t *item = _lv_ll_get_head(&jpeg_decomp_list); item;
             item = _lv_ll_get_next(&jpeg_decomp_list, item))
            if (item->image_container == item_container) cancel_thumbnail(item);
        lv_lru_remove(thumbnail_cache, &item_container, sizeof(item_container));
        lv_mem_free(t->jpg_info->thumb_path);
        lv_mem_free(t->jpg_info);
    }
    if (t->shadow_img && lv_obj_is_valid(t->shadow_img)) lv_obj_del(t->shadow_img);
    item_container->user_data = NULL;
    lv_mem_free(t);
}

/* Only plain data crosses from the worker to the UI. The UI owns all
 * parsers, tiles and focus. A newer request marks an in-flight result stale. */
typedef struct scan_item
{
    int db_id;
    char title[MAX_META_LEN];
    char path[DASH_MAX_PATH]; /* Launch path until a local thumbnail is found. */
    char title_id[9];
    bool favorite, hidden, has_art;
    struct scan_item *next;
} scan_item_t;

typedef struct
{
    int page;
    char query[SQL_MAX_COMMAND_LEN];
    char filter[DASH_SEARCH_QUERY_LEN];
    bool show_hidden, failed, scan_network;
    scan_item_t *head, *tail;
    SDL_atomic_t done;
    SDL_Thread *thread;
} page_scan_t;

static page_scan_t scan;
static bool network_rescan_pending;
static uint32_t next_cover_request;
static lv_timer_t *scan_timer;

static int item_scan_callback(void *param, int argc, char **argv, char **names)
{
    page_scan_t *job = param;
    (void)names;
    if (argc != 6 || !argv[0] || !argv[1] || !argv[2] || !argv[3] || !argv[4] ||
        strlen(argv[2]) <= 3 || strlen(argv[2]) >= DASH_MAX_PATH ||
        !dash_title_matches_search(argv[1], job->filter) ||
        (!job->show_hidden && atoi(argv[4])))
        return 0;

    scan_item_t *item = calloc(1, sizeof(*item));
    if (!item)
    {
        job->failed = true;
        return 1;
    }
    item->db_id = atoi(argv[0]);
    strncpy(item->title, argv[1], sizeof(item->title) - 1);
    strcpy(item->path, argv[2]);
    if (argv[5] && strlen(argv[5]) == 8) strcpy(item->title_id, argv[5]);
    item->favorite = atoi(argv[3]) != 0;
    item->hidden = atoi(argv[4]) != 0;
    if (job->tail) job->tail->next = item;
    else job->head = item;
    job->tail = item;
    return 0;
}

static int db_scan_thread_f(void *param)
{
    page_scan_t *job = param;
    if (job->scan_network) dash_smb_scan();
    db_command_with_callback(job->query, item_scan_callback, job);
    /* File I/O runs after SQLite releases the database mutex. */
    for (scan_item_t *item = job->head; item; item = item->next)
    {
        char thumb[DASH_MAX_PATH];
        if (dash_cover_find_cached(item->path, item->title_id, thumb, sizeof(thumb)))
        {
            strcpy(item->path, thumb);
            item->has_art = true;
        }
    }
    SDL_AtomicSet(&job->done, 1);
    return 0;
}

static void attach_thumbnail(lv_obj_t *tile, const char *path)
{
    title_t *t = tile->user_data;
    if (t->jpg_info) return;
    jpg_info_t *info = lv_mem_alloc(sizeof(*info));
    if (!info) return;
    lv_memset(info, 0, sizeof(*info));
    info->thumb_path = lv_strdup(path);
    if (!info->thumb_path)
    {
        lv_mem_free(info);
        return;
    }
    info->target_h = lv_obj_get_height(tile);
    info->target_w = library_view() == DASH_VIEW_LIST ? info->target_h : lv_obj_get_width(tile);
    t->jpg_info = info;
    lv_obj_add_event_cb(tile, update_thumbnail_callback, LV_EVENT_DRAW_MAIN_END, NULL);
    lv_obj_invalidate(tile);
}

void dash_scroller_apply_thumbnail(uint32_t request, const char *thumb_path)
{
    if (!request || !thumb_path || !thumb_path[0]) return;
    lvgl_getlock();
    /* Row IDs can be reused during a rescan. A request expires with its tile. */
    for (int page = 0; page < DASH_LIBRARY_PAGES; ++page)
    {
        parse_handle_t *p = parsers[page];
        if (!p || p->loading) continue;
        int count = lv_obj_get_child_cnt(p->scroller);
        for (int i = 1; i < count; ++i)
        {
            lv_obj_t *tile = lv_obj_get_child(p->scroller, i);
            title_t *t = tile->user_data;
            if (t->cover_request != request) continue;
            t->cover_request = 0;
            attach_thumbnail(tile, thumb_path);
            lvgl_removelock();
            return;
        }
    }
    lvgl_removelock();
}

static void add_tile(lv_obj_t *scroller, const scan_item_t *item)
{
    title_t *t = lv_mem_alloc(sizeof(*t));
    if (!t) return;
    lv_memset(t, 0, sizeof(*t));
    t->db_id = item->db_id;
    t->rail_index = lv_obj_get_child_cnt(scroller);
    strcpy(t->title, item->title);

    lv_obj_t *tile = lv_obj_create(scroller);
    tile->user_data = t;
    lv_obj_add_style(tile, &rail_tile_style, LV_PART_MAIN);
    lv_obj_clear_flag(tile, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_GESTURE_BUBBLE | LV_OBJ_FLAG_SCROLL_CHAIN);
    lv_obj_set_size(tile, DASH_TILE_W * SIZE_PCT_DEFAULT / 100, DASH_TILE_H * SIZE_PCT_DEFAULT / 100);
    lv_obj_set_style_opa(tile, OPA_DEFAULT, LV_PART_MAIN);

    if (item->has_art)
        attach_thumbnail(tile, item->path);
    else
    {
        if (!++next_cover_request) ++next_cover_request;
        t->cover_request = next_cover_request;
        dash_cover_request(t->cover_request, item->path, item->title_id);
        lv_obj_t *grad = lv_obj_create(tile);
        lv_obj_set_size(grad, lv_pct(100), lv_pct(40));
        lv_obj_align(grad, LV_ALIGN_BOTTOM_MID, 0, 0);
        lv_obj_set_style_bg_color(grad, lv_color_black(), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(grad, 180, LV_PART_MAIN);
        lv_obj_set_style_bg_grad_color(grad, lv_color_black(), LV_PART_MAIN);
        lv_obj_set_style_bg_grad_dir(grad, LV_GRAD_DIR_VER, LV_PART_MAIN);
        lv_obj_set_style_bg_main_stop(grad, 0, LV_PART_MAIN);
        lv_obj_set_style_bg_grad_stop(grad, 255, LV_PART_MAIN);
        lv_obj_set_style_border_width(grad, 0, LV_PART_MAIN);
        lv_obj_set_style_radius(grad, 0, LV_PART_MAIN);
        lv_obj_set_style_pad_all(grad, 0, LV_PART_MAIN);
        lv_obj_clear_flag(grad, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    }

    t->title_lbl = lv_label_create(tile);
    lv_obj_set_style_text_font(t->title_lbl, &dash_font_ui_16, LV_PART_MAIN);
    lv_obj_set_style_text_color(t->title_lbl, lv_color_white(), LV_PART_MAIN);
    lv_obj_set_width(t->title_lbl, DASH_TILE_W - 28);
    lv_label_set_text(t->title_lbl, item->title);
    lv_label_set_long_mode(t->title_lbl, LV_LABEL_LONG_DOT);
    lv_obj_align(t->title_lbl, LV_ALIGN_BOTTOM_LEFT, 14, -12);

    lv_group_add_obj(lv_group_get_default(), tile);
    lv_obj_add_event_cb(tile, item_selection_callback, LV_EVENT_KEY, NULL);
    lv_obj_add_event_cb(tile, item_selection_callback, LV_EVENT_FOCUSED, NULL);
    lv_obj_add_event_cb(tile, item_deletion_callback, LV_EVENT_DELETE, NULL);

    t->shadow_img = lv_img_create(rail_wrap);
    lv_img_set_src(t->shadow_img, &shadow_unfocused_img);
    lv_obj_clear_flag(t->shadow_img, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(t->shadow_img, LV_OBJ_FLAG_IGNORE_LAYOUT | LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_to_index(t->shadow_img, 0);
    if (item->favorite)
    {
        lv_obj_t *star = lv_label_create(tile);
        lv_label_set_text(star, LV_SYMBOL_OK);
        lv_obj_set_style_text_color(star, lv_color_hex(0xA7C080), LV_PART_MAIN);
        lv_obj_align(star, LV_ALIGN_TOP_RIGHT, -10, 8);
    }
    if (item->hidden)
    {
        lv_obj_t *hid = lv_label_create(tile);
        lv_label_set_text(hid, "H");
        lv_obj_set_style_text_color(hid, lv_color_hex(0xE67E80), LV_PART_MAIN);
        lv_obj_align(hid, LV_ALIGN_TOP_LEFT, 10, 8);
    }
}

static void dash_scroller_get_sort_strings(unsigned int sort_index, const char **sort_by, const char **order_by)
{
    switch (sort_index)
    {
    case DASH_SORT_RATING:       *sort_by = SQL_TITLE_RATING;       *order_by = "DESC"; break;
    case DASH_SORT_LAST_LAUNCH:  *sort_by = SQL_TITLE_LAST_LAUNCH;  *order_by = "DESC"; break;
    case DASH_SORT_RELEASE_DATE: *sort_by = SQL_TITLE_RELEASE_DATE; *order_by = "DESC"; break;
    default:                     *sort_by = SQL_TITLE_NAME;          *order_by = "ASC";
    }
}

static void build_page_query(page_scan_t *job, const char *page_title)
{
    static const char columns[] =
        "SELECT t.id,t.title,t.launch_path,"
        "EXISTS(SELECT 1 FROM favorites WHERE launch_path=t.launch_path),"
        "EXISTS(SELECT 1 FROM hidden WHERE launch_path=t.launch_path),t.title_id ";
    if (!strcmp(page_title, "Favorites"))
    {
        /* Prefer a scanned title, falling back to a browser-only Recent row.
         * A path present on multiple pages still produces exactly one tile. */
        sqlite3_snprintf(sizeof(job->query), job->query,
            "%s FROM favorites f JOIN " SQL_TITLES_NAME " t ON t.id=("
            "SELECT x.id FROM " SQL_TITLES_NAME " x WHERE x.launch_path=f.launch_path"
            " ORDER BY x.page='__RECENT__',x.id LIMIT 1) ORDER BY f.starred_at DESC,f.launch_path", columns);
    }
    else if (!strcmp(page_title, "Recent"))
    {
        sqlite3_snprintf(sizeof(job->query), job->query,
            "%s FROM " SQL_TITLES_NAME " t WHERE " SQL_TITLE_LAST_LAUNCH " != '0' AND "
            SQL_TITLE_LAST_LAUNCH " > %Q ORDER BY " SQL_TITLE_LAST_LAUNCH " DESC LIMIT %d",
            columns, dash_settings.earliest_recent_date, dash_settings.max_recent_items);
    }
    else
    {
        int sort_index = 0;
        const char *sort_by, *order_by;
        dash_scroller_get_sort_value(page_title, &sort_index);
        dash_scroller_get_sort_strings(sort_index, &sort_by, &order_by);
        sqlite3_snprintf(sizeof(job->query), job->query,
            "%s FROM " SQL_TITLES_NAME " t WHERE t.page=%Q ORDER BY %s COLLATE NOCASE %s",
            columns, page_title, sort_by, order_by);
    }
}

static void discard_scan(void)
{
    while (scan.head)
    {
        scan_item_t *next = scan.head->next;
        free(scan.head);
        scan.head = next;
    }
    scan.tail = NULL;
    scan.page = -1;
}

static void publish_scan(void)
{
    parse_handle_t *p = parsers[scan.page];
    if (!p || p->dirty) return;
    lv_obj_t *scroller = p->scroller;
    bool active = scroller == rail;
    if (active)
    {
        /* Move focus off the outgoing tile before LVGL removes it. */
        suppress_focus_anim = true;
        dash_focus_change(lv_obj_get_child(scroller, 0));
    }
    while (lv_obj_get_child_cnt(scroller) > 1)
        lv_obj_del(lv_obj_get_child(scroller, -1));
    if (!scan.failed)
    {
        shadows_init();
        for (scan_item_t *item = scan.head; item; item = item->next)
            add_tile(scroller, item);
    }
    p->loading = false;
    if (active)
    {
        dash_scroller_set_page();
        if (lv_obj_get_child_cnt(rail) > 1) startup_select = false;
    }
    else if (startup_select && lv_obj_get_child_cnt(scroller) > 1 && lv_obj_get_child_cnt(rail) <= 1)
    {
        startup_select = false;
        dash_scroller_set_page_index(scan.page);
    }
}

static void scan_tick(lv_timer_t *timer)
{
    (void)timer;
    if (scan.page >= 0)
    {
        if (!SDL_AtomicGet(&scan.done)) return;
        if (scan.thread)
        {
            SDL_WaitThread(scan.thread, NULL);
            scan.thread = NULL;
        }
        /* A menu can have a saved pointer to the currently focused tile. */
        if (dash_focus_in_menu() && !parsers[scan.page]->dirty) return;
        if (scan.scan_network)
        {
            /* The network scan may have replaced rows already displayed in
             * the two derived pages, even when this result became stale. */
            dash_scroller_reload_page("Favorites");
            dash_scroller_reload_page("Recent");
        }
        publish_scan();
        discard_scan();
    }

    int count = dash_scroller_get_page_count();
    for (int offset = 0; offset < count; ++offset)
    {
        int index = (page_current + offset) % count;
        parse_handle_t *p = parsers[index];
        if (!p->dirty) continue;
        p->dirty = false;
        scan.page = index;
        scan.failed = false;
        scan.show_hidden = dash_hidden_show_hidden();
        scan.scan_network = network_rescan_pending && !strcmp(p->page_title, "Network");
        if (scan.scan_network) network_rescan_pending = false;
        strcpy(scan.filter, p->search);
        build_page_query(&scan, p->page_title);
        SDL_AtomicSet(&scan.done, 0);
        scan.thread = SDL_CreateThread(db_scan_thread_f, "library_page", &scan);
        if (!scan.thread) db_scan_thread_f(&scan);
        break;
    }
}

void dash_scroller_shutdown(void)
{
    dash_cover_shutdown();
    jpeg_decoder_deinit();
    if (scan_timer) lv_timer_del(scan_timer);
    scan_timer = NULL;
    if (scan.thread) SDL_WaitThread(scan.thread, NULL);
    scan.thread = NULL;
    dash_smb_shutdown();
    discard_scan();
}

void dash_scroller_reload_page(const char *page_title)
{
    if (!page_title) return;
    startup_select = false;
    for (int i = 0; i < DASH_LIBRARY_PAGES; ++i)
    {
        parse_handle_t *p = parsers[i];
        if (p && !strcmp(page_title, p->page_title))
            p->dirty = p->loading = true;
    }
}

static bool is_disk_page(const char *name)
{
    return name && strcmp(name, "Favorites") && strcmp(name, "Recent") && strcmp(name, "Network");
}

void dash_scroller_rescan_page(const char *page_title)
{
    if (page_title && !strcmp(page_title, "Network")) network_rescan_pending = true;
    if (is_disk_page(page_title))
    {
        db_rebuild_page(dash_search_paths, page_title);
        dash_scroller_reload_page("Favorites");
        dash_scroller_reload_page("Recent");
    }
    dash_scroller_reload_page(page_title);
}

void dash_scroller_rescan_all(void)
{
    network_rescan_pending = true;
    int count = dash_scroller_get_page_count();
    for (int i = 0; i < count; ++i)
    {
        const char *name = parsers[i]->page_title;
        if (is_disk_page(name)) db_rebuild_page(dash_search_paths, name);
    }
    /* Rebuild the two derived pages once, after all source IDs are final. */
    for (int i = 0; i < count; ++i)
        dash_scroller_reload_page(parsers[i]->page_title);
}

static void cache_free(void *value)
{
    title_t *t = value;
    jpg_info_t *info = t->jpg_info;
    lv_obj_t *canvas = info->canvas;
    info->canvas = NULL;
    info->w = info->h = 0;
    if (canvas) lv_obj_del(canvas);
    free(info->mem);
    info->mem = info->image = NULL;
    tile_show_title(t, true);
}

static void jpeg_clear_timer(lv_timer_t *timer)
{
    (void)timer;
    for (jpeg_ll_value_t *item = _lv_ll_get_head(&jpeg_decomp_list); item;
         item = _lv_ll_get_next(&jpeg_decomp_list, item))
    {
        lv_obj_t *tile = item->image_container;
        if (!tile) continue;
        title_t *t = tile->user_data;
        if (!lv_obj_is_visible(tile) && !t->jpg_info->prevent_abort)
            cancel_thumbnail(item);
    }
}

/* ============================================================
 *  Public API
 * ============================================================ */
void dash_scroller_apply_view(void)
{
    if (dash_settings.library_view > DASH_VIEW_LIST)
        dash_settings.library_view = DASH_VIEW_RAIL;
    dash_scroller_set_page();
}

void dash_scroller_set_page()
{
    int page_max = dash_scroller_get_page_count();
    if (page_max <= 0) return;
    page_current = LV_CLAMP(0, page_current, page_max - 1);

    dash_printf(LEVEL_TRACE, "[PAGE] dash_scroller_set_page: page_current=%d page_max=%d\n",
                page_current, page_max);

    /* Find the parser for the current page and make its scroller the active rail */
    if (parsers[page_current] == NULL)
    {
        dash_printf(LEVEL_WARN, "[PAGE] parser[%d] is NULL!\n", page_current);
        return;
    }

    rail = parsers[page_current]->scroller;
    dash_scroller_search_update_status();
    selected_index = LV_MAX(1, selected_index);
    prev_dot_sel = -1;  /* force dot rebuild on page switch */

    int child_cnt = lv_obj_get_child_cnt(rail);
    dash_printf(LEVEL_TRACE, "[PAGE] rail=%p child_cnt=%d selected_index=%d page='%s'\n",
                (void *)rail, child_cnt, selected_index, parsers[page_current]->page_title);
    if (child_cnt <= 1)
    {
        selected_index = 0;
        dash_printf(LEVEL_TRACE, "[PAGE] No items (only null item), selected_index=0\n");

        /* Show empty page message */
        dash_scroller_show_empty();
    }
    else
    {
        selected_index = LV_CLAMP(1, selected_index, child_cnt - 1);
        dash_printf(LEVEL_TRACE, "[PAGE] Has %d items, selected_index=%d\n", child_cnt - 1, selected_index);
        /* Hide empty label if visible */
        if (empty_page_label)
            lv_obj_add_flag(empty_page_label, LV_OBJ_FLAG_HIDDEN);
    }

    /* Show only the active page's scroller (and shadows), hide others */
    for (int i = 0; i < DASH_LIBRARY_PAGES; i++)
    {
        if (parsers[i] == NULL) continue;
        lv_obj_t *sc = parsers[i]->scroller;
        bool active = (i == page_current);

        if (active)
            lv_obj_clear_flag(sc, LV_OBJ_FLAG_HIDDEN);
        else
            lv_obj_add_flag(sc, LV_OBJ_FLAG_HIDDEN);

        /* Show/hide shadow images for this page's tiles */
        int cnt = lv_obj_get_child_cnt(sc);
        for (int j = 1; j < cnt; j++)
        {
            lv_obj_t *tile = lv_obj_get_child(sc, j);
            title_t *tt = tile ? tile->user_data : NULL;
            if (tt && tt->shadow_img)
            {
                if (active)
                    lv_obj_clear_flag(tt->shadow_img, LV_OBJ_FLAG_HIDDEN);
                else
                    lv_obj_add_flag(tt->shadow_img, LV_OBJ_FLAG_HIDDEN);
            }
        }
    }

    /* Position the rail and set initial focus */
    rail_update_focus(false);

    /* Don't steal focus when tab bar navigation is active */
    if (!dash_tab_nav_is_active() && !dash_focus_in_menu())
    {
        dash_focus_set_final(lv_obj_get_child(rail, 0));
        if (child_cnt > 1)
        {
            /* Suppress the animated rail_update that LV_EVENT_FOCUSED triggers —
             * tiles are already at correct positions from rail_update_focus(false) above. */
            suppress_focus_anim = true;
            lv_obj_t *focus_item = lv_obj_get_child(rail, selected_index);
            dash_focus_change(focus_item);
        }
        else
        {
            dash_focus_change(lv_obj_get_child(rail, 0));
        }
    }
}

void dash_scroller_init()
{
    lv_coord_t scr_w = lv_obj_get_width(lv_scr_act());
    lv_coord_t scr_h = lv_obj_get_height(lv_scr_act());
    page_current = dash_settings.startup_page_index;
    selected_index = 1;

    lv_memset(parsers, 0, sizeof(parsers));
    thumbnail_cache = lv_lru_create(thumbnail_cache_size, DASH_TILE_W * DASH_TILE_H * DASH_JPEG_BPP,
                                    cache_free, NULL);

    jpeg_decoder_init(DASH_JPEG_BPP * 8, 256);
    _lv_ll_init(&jpeg_decomp_list, sizeof(jpeg_ll_value_t));
    lv_timer_create(jpeg_clear_timer, LV_DISP_DEF_REFR_PERIOD, NULL);

    /* Rail viewport: occupies the space between hero strip and meta row */
    rail_wrap = lv_obj_create(lv_scr_act());
    lv_obj_set_size(rail_wrap, scr_w, scr_h - 140 - 120); /* 140px from top, 120px from bottom */
    lv_obj_set_pos(rail_wrap, 0, 140);
    lv_obj_set_style_bg_opa(rail_wrap, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(rail_wrap, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(rail_wrap, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(rail_wrap, 0, LV_PART_MAIN);
    lv_obj_clear_flag(rail_wrap, LV_OBJ_FLAG_SCROLLABLE);

    search_draft[0] = '\0';
    search_status_label = lv_label_create(lv_scr_act());
    lv_obj_set_style_text_font(search_status_label, &dash_font_ui_16, LV_PART_MAIN);
    lv_obj_set_style_text_color(search_status_label, EF_FG_MUTED, LV_PART_MAIN);
    lv_obj_align(search_status_label, LV_ALIGN_TOP_MID, 0, 112);
    lv_obj_add_flag(search_status_label, LV_OBJ_FLAG_HIDDEN);

    /* Indicator dots container — centered below the rail area */
    dots_container = lv_obj_create(lv_scr_act());
    lv_obj_set_size(dots_container, LV_SIZE_CONTENT, 10);
    lv_obj_align(dots_container, LV_ALIGN_TOP_MID, 0, scr_h - 130); /* ~y=590 */
    lv_obj_set_style_bg_opa(dots_container, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(dots_container, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(dots_container, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_column(dots_container, 6, LV_PART_MAIN);
    lv_obj_set_layout(dots_container, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(dots_container, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(dots_container, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(dots_container, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
}

static void create_page(int index, const char *name)
{
    parse_handle_t *p = lv_mem_alloc(sizeof(*p));
    lv_memset(p, 0, sizeof(*p));
    parsers[index] = p;
    strncpy(p->page_title, name, sizeof(p->page_title) - 1);
    p->dirty = p->loading = true;
    lv_obj_t *scroller = p->scroller = lv_obj_create(rail_wrap);
    lv_obj_set_size(scroller, lv_obj_get_width(rail_wrap), lv_obj_get_height(rail_wrap));
    lv_obj_set_pos(scroller, 0, 0);
    lv_obj_set_style_bg_opa(scroller, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(scroller, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(scroller, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(scroller, 0, LV_PART_MAIN);
    lv_obj_clear_flag(scroller, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(scroller, LV_OBJ_FLAG_HIDDEN);

    /* Keep a focus target for navigation and clearing a zero-result search. */
    title_t *t = lv_mem_alloc(sizeof(*t));
    lv_memset(t, 0, sizeof(*t));
    t->db_id = -1;
    strcpy(t->title, "No item selected");
    lv_obj_t *spacer = lv_obj_create(scroller);
    spacer->user_data = t;
    lv_obj_add_flag(spacer, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_size(spacer, 0, 0);
    lv_group_add_obj(lv_group_get_default(), spacer);
    lv_obj_add_event_cb(spacer, item_selection_callback, LV_EVENT_KEY, NULL);
    lv_obj_add_event_cb(spacer, item_selection_callback, LV_EVENT_FOCUSED, NULL);
    lv_obj_add_event_cb(spacer, item_deletion_callback, LV_EVENT_DELETE, NULL);
}

void dash_scroller_scan_db(void)
{
    toml_array_t *pages = toml_array_in(dash_search_paths, "pages");
    int count = pages ? LV_MIN(toml_array_nelem(pages), DASH_MAX_PAGES) : 0;
    char *names[DASH_MAX_PAGES] = {0};
    bool has_favorites = false, has_network = false;
    int insert_at = count;
    for (int i = 0; i < count; ++i)
    {
        toml_datum_t name = toml_string_in(toml_table_at(pages, i), "name");
        if (!name.ok) continue;
        names[i] = name.u.s;
        if (!strcmp(names[i], "Favorites")) has_favorites = true;
        if (!strcmp(names[i], "Recent")) insert_at = i + 1;
        if (!strcmp(names[i], "Network")) has_network = true;
    }

    lv_obj_update_layout(rail_wrap);
    int next = 0;
    for (int i = 0; i <= count; ++i)
    {
        if (!has_favorites && i == insert_at) create_page(next++, "Favorites");
        if (i < count && names[i])
        {
            create_page(next++, names[i]);
            lv_mem_free(names[i]);
        }
    }
    if (!has_network) create_page(next++, "Network");
    network_rescan_pending = true;
    page_current = LV_CLAMP(0, page_current, next - 1);
    rail = parsers[page_current]->scroller;
    startup_select = true;
    scan.page = -1;
    scan_timer = lv_timer_create(scan_tick, LV_DISP_DEF_REFR_PERIOD, NULL);
    lv_timer_ready(scan_timer);
}

void dash_scroller_clear_empty_label(void)
{
    if (empty_page_label)
        lv_obj_add_flag(empty_page_label, LV_OBJ_FLAG_HIDDEN);
}

void dash_scroller_restore_focus(void)
{
    /* Restore focus to the currently selected tile without resetting
     * selection or re-snapping positions. Used when returning from
     * tab nav to the same page. */
    if (!rail) return;
    int child_cnt = lv_obj_get_child_cnt(rail);
    if (child_cnt <= 1)
    {
        selected_index = 0;
        dash_focus_set_final(lv_obj_get_child(rail, 0));
        dash_focus_change(lv_obj_get_child(rail, 0));
        return;
    }
    /* selected_index may have been corrupted by LVGL focus cycling during
     * tab nav — use the saved origin value instead. */
    extern int tab_nav_origin_sel;
    selected_index = LV_CLAMP(1, tab_nav_origin_sel, child_cnt - 1);
    dash_printf(LEVEL_TRACE, "[RESTORE] origin_sel=%d selected_index=%d child_cnt=%d\n",
                tab_nav_origin_sel, selected_index, child_cnt);

    suppress_focus_anim = true;
    dash_focus_set_final(lv_obj_get_child(rail, 0));
    lv_obj_t *tile = lv_obj_get_child(rail, selected_index);
    if (tile)
        dash_focus_change(tile);
    rail_update_focus(false);
}

void dash_scroller_set_page_index(int index)
{
    int page_count = dash_scroller_get_page_count();
    if (index < 0 || index >= page_count) return;
    startup_select = false;
    page_current = index;
    selected_index = 1;
    dash_scroller_set_page();
    dash_scroller_sync_tab();
}

const char *dash_scroller_get_title(int index)
{
    if (index < 0 || index >= DASH_LIBRARY_PAGES || parsers[index] == NULL) return NULL;
    return parsers[index]->page_title;
}

const char *dash_scroller_get_current_title(void)
{
    if (parsers[page_current])
        return parsers[page_current]->page_title;
    return NULL;
}

int dash_scroller_get_page_count()
{
    int cnt = 0;
    for (int i = 0; i < DASH_LIBRARY_PAGES; i++)
    {
        if (parsers[i]) cnt = i + 1;
    }
    return cnt;
}

bool dash_scroller_get_sort_value(const char *page_title, int *sort_value)
{
    if (page_title == NULL || sort_value == NULL) return false;

    const char *valueStart = strstr(dash_settings.sort_strings, page_title);
    if (valueStart == NULL) return false;

    valueStart += strlen(page_title) + 1;
    int value;
    if (sscanf(valueStart, "%d", &value) != 1) return false;

    value = LV_CLAMP(0, value, DASH_SORT_MAX - 1);
    *sort_value = value;
    return true;
}

void dash_scroller_resort_page(const char *page_title)
{
    dash_scroller_reload_page(page_title);
}

/* ── Remote debug accessors ── */

int dash_scroller_get_page_current(void) { return page_current; }
int dash_scroller_get_selected_index(void) { return selected_index; }

int dash_scroller_get_item_count(void)
{
    if (!rail) return 0;
    int cnt = lv_obj_get_child_cnt(rail);
    return (cnt > 1) ? cnt - 1 : 0; /* subtract null item */
}

int dash_scroller_get_item_id(int index)
{
    if (!parsers[page_current] || parsers[page_current]->loading ||
        index < 1 || index > dash_scroller_get_item_count())
        return -1;
    lv_obj_t *tile = lv_obj_get_child(rail, index);
    title_t *t = tile ? tile->user_data : NULL;
    return t ? t->db_id : -1;
}

const char *dash_scroller_get_focused_title(void)
{
    if (!rail) return NULL;
    int cnt = lv_obj_get_child_cnt(rail);
    if (selected_index < 1 || selected_index >= cnt) return NULL;
    lv_obj_t *tile = lv_obj_get_child(rail, selected_index);
    if (!tile) return NULL;
    title_t *t = tile->user_data;
    return t ? t->title : NULL;
}

/* ── Snapshot for remote status ── */
static int scroller_snapshot(char *buf, int size)
{
    int page = page_current;
    const char *page_name = dash_scroller_get_title(page);
    int sel = selected_index;
    int total = dash_scroller_get_item_count();
    const char *focused = dash_scroller_get_focused_title();
    int tab = dash_get_tab();
    int page_count = dash_scroller_get_page_count();

    int pos = 0;
    pos += dash_snapshot_printf(buf + pos, size - pos, "[rail]\n");
    pos += dash_snapshot_printf(buf + pos, size - pos, "tab=%d\n", tab);
    pos += dash_snapshot_printf(buf + pos, size - pos, "page=%d/%d name=\"%s\"\n",
                    page + 1, page_count, page_name ? page_name : "?");
    pos += dash_snapshot_printf(buf + pos, size - pos, "selected=%d/%d\n", sel, total);
    pos += dash_snapshot_printf(buf + pos, size - pos, "title=\"%s\"\n", focused ? focused : "");
    pos += dash_snapshot_printf(buf + pos, size - pos, "search=\"%s\"\n", page_name ? parsers[page]->search : "");

    /* List nearby tiles for context */
    if (rail) {
        int cnt = lv_obj_get_child_cnt(rail);
        int start = (sel - 3 > 1) ? sel - 3 : 1;
        int end = (sel + 3 < cnt - 1) ? sel + 3 : cnt - 1;
        pos += dash_snapshot_printf(buf + pos, size - pos, "visible_tiles=");
        for (int i = start; i <= end && pos < size - 1; i++) {
            lv_obj_t *tile = lv_obj_get_child(rail, i);
            if (!tile) continue;
            title_t *t = tile->user_data;
            const char *name = (t && t->title[0]) ? t->title : "?";
            pos += dash_snapshot_printf(buf + pos, size - pos, "%s\"%s\"",
                            i > start ? ", " : "", name);
            if (i == sel)
                pos += dash_snapshot_printf(buf + pos, size - pos, " [SELECTED]");
        }
        pos += dash_snapshot_printf(buf + pos, size - pos, "\n");
    }

    return pos;
}

void dash_scroller_snapshot_register(void)
{
    dash_snapshot_register(scroller_snapshot);
}
