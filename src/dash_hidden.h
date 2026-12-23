// SPDX-License-Identifier: MIT
#ifndef _DASH_HIDDEN_H
#define _DASH_HIDDEN_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>

void dash_hidden_init(void);
bool dash_hidden_contains(const char *launch_path);
void dash_hidden_hide(const char *launch_path);
void dash_hidden_unhide(const char *launch_path);
/* Toggle hidden state. Returns true if the title is hidden afterwards. */
bool dash_hidden_toggle(const char *launch_path);
bool dash_hidden_show_hidden(void);
bool *dash_hidden_show_hidden_ptr(void);
void dash_hidden_set_show_hidden(bool show);

#ifdef __cplusplus
}
#endif

#endif
