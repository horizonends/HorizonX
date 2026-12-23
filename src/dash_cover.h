// SPDX-License-Identifier: MIT
// Download missing cover art and cache it for later launches.

#ifndef DASH_COVER_H
#define DASH_COVER_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void dash_cover_init(void);
void dash_cover_save(void);
bool *dash_cover_enabled_ptr(void);
bool dash_cover_find_cached(const char *launch_path, const char *title_id, char *out, unsigned out_len);
void dash_cover_request(int db_id, const char *launch_path, const char *title_id);

#ifdef __cplusplus
}
#endif

#endif
