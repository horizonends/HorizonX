// SPDX-License-Identifier: MIT
// Optional per-game background music.

#ifndef DASH_MUSIC_H
#define DASH_MUSIC_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void dash_music_init(void);
void dash_music_focus_title(int db_id);
void dash_music_stop(void);
void dash_music_shutdown(void);
bool *dash_music_enabled_ptr(void);
uint8_t *dash_music_volume_ptr(void);
uint8_t *dash_music_ui_volume_ptr(void);
void dash_music_save(void);
void dash_music_apply_settings(void);

#ifdef __cplusplus
}
#endif

#endif
