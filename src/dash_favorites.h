// SPDX-License-Identifier: MIT
#ifndef _DASH_FAVORITES_H
#define _DASH_FAVORITES_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>

void dash_favorites_init(void);
bool dash_favorites_contains(const char *launch_path);
/* Toggle favorite state. Returns true if the title is a favorite afterwards. */
bool dash_favorites_toggle(const char *launch_path);

#ifdef __cplusplus
}
#endif

#endif
