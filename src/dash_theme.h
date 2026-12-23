// SPDX-License-Identifier: MIT
// Drop-in themes and an optional custom wallpaper.

#ifndef DASH_THEME_H
#define DASH_THEME_H

#include <stdbool.h>
#include <stdint.h>
#include <lvgl.h>

#ifdef __cplusplus
extern "C" {
#endif

void dash_theme_init(void);
lv_color_t dash_theme_accent(lv_color_t fallback);
void dash_theme_show_wallpaper(void);
void dash_theme_hide_wallpaper(void);
int dash_theme_count(void);
const char *dash_theme_label(int index);
int dash_theme_selected(void);
void dash_theme_select(int index);
uint8_t *dash_theme_index_ptr(void);
bool *dash_theme_wallpaper_ptr(void);
void dash_theme_save(void);
void dash_theme_apply(void);

#ifdef __cplusplus
}
#endif

#endif
