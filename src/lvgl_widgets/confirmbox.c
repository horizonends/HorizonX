// SPDX-License-Identifier: MIT
// SPDX-FileCopyrightText: 2022 Ryzee119

#include "../sodiumx.h"

static const int key_escape = LV_KEY_ESC;

typedef struct confirmbox_cb
{
    lv_obj_t *parent;
    menuitem_cb_t cb;
    const void *param;
} confirmbox_cb_t;

static void confirmbox_cancel(void *param)
{
    confirmbox_cb_t *cb = param;
    lv_event_send(cb->parent, LV_EVENT_KEY, (void *)&key_escape);
}

static void confirmbox_deleted(lv_event_t *event)
{
    lv_mem_free(lv_event_get_user_data(event));
}

static void confirmbox_accept(void *param)
{
    confirmbox_cb_t *cb = param;
    /* Restore the previous focus before the action can open another dialog.
     * The file browser owns its path until this confirmation is deleted. */
    lv_obj_t *window = lv_obj_get_parent(cb->parent);
    dash_focus_pop_depth();
    lv_obj_add_flag(window, LV_OBJ_FLAG_HIDDEN);
    cb->cb((void *)cb->param);
    if (lv_obj_is_valid(window)) lv_obj_del(window);
}

lv_obj_t *confirmbox_open(const char *btn_str, menuitem_cb_t accept_cb, const void *accept_param)
{
    confirmbox_cb_t *cb = lv_mem_alloc(sizeof(confirmbox_cb_t));
    cb->cb = accept_cb;
    cb->param = accept_param;

    menu_items_t items[] =
    {
        {"Cancel", confirmbox_cancel, cb, NULL},
        {btn_str, confirmbox_accept, cb, NULL},
    };

    cb->parent = menu_open(items, DASH_ARRAY_SIZE(items));
    lv_obj_add_event_cb(cb->parent, confirmbox_deleted, LV_EVENT_DELETE, cb);
    return cb->parent;
}
