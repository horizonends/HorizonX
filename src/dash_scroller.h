// SPDX-License-Identifier: MIT
// SPDX-FileCopyrightText: 2022 Ryzee119

#ifndef _DASH_SCROLLER_H
#define _DASH_SCROLLER_H

#ifdef __cplusplus
extern "C" {
#endif

#include "sodiumx.h"

#define DASH_SORT_A_Z 0
#define DASH_SORT_RATING 1
#define DASH_SORT_LAST_LAUNCH 2
#define DASH_SORT_RELEASE_DATE 3
#define DASH_SORT_MAX 4

void dash_scroller_init(void);
void dash_scroller_scan_db(void);
void dash_scroller_shutdown(void);
void dash_scroller_set_page(void);
void dash_scroller_set_page_index(int index);
void dash_scroller_clear_empty_label(void);
const char *dash_scroller_get_title(int index);
bool dash_scroller_get_sort_value(const char *page_title, int *sort_value);
void dash_scroller_resort_page(const char *page_title);
void dash_scroller_rescan_all(void);
void dash_scroller_rescan_page(const char *page_title);
void dash_scroller_reload_page(const char *page_title);
void dash_scroller_restore_focus(void);
int dash_scroller_get_item_count(void);
/* One-based index into the current, filtered library. */
int dash_scroller_get_item_id(int index);
int dash_scroller_get_page_current(void);
int dash_scroller_get_selected_index(void);
int dash_scroller_get_page_count();
const char *dash_scroller_get_current_title(void);
void dash_scroller_search_open(void);
void dash_scroller_search_clear(void);
bool dash_scroller_search_active(void);
void dash_scroller_apply_view(void);
void dash_scroller_apply_thumbnail(uint32_t request, const char *thumb_path);
#ifdef __cplusplus
}
#endif

#endif
