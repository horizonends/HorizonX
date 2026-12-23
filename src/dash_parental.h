// SPDX-License-Identifier: MIT
// Parental lock for selected games.

#ifndef DASH_PARENTAL_H
#define DASH_PARENTAL_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

void dash_parental_init(void);
bool dash_parental_has_password(void);
bool dash_parental_is_locked(const char *launch_path);
void dash_parental_toggle(const char *launch_path);
void dash_parental_set_password(const char *password);
char *dash_parental_password_buf(void);
int dash_parental_password_buf_size(void);
void dash_parental_commit_password(void);
bool dash_parental_consume_launch_pass(void);
void dash_parental_challenge(void (*on_ok)(void));
void dash_parental_allow_next_launch(void);
void dash_parental_guard_settings(void (*open_settings)(void));

#ifdef __cplusplus
}
#endif

#endif
