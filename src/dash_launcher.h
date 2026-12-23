// SPDX-License-Identifier: MIT
// SPDX-FileCopyrightText: 2022 Ryzee119

#ifndef _DASH_LAUNCHER_H
#define _DASH_LAUNCHER_H

#ifdef __cplusplus
extern "C" {
#endif

#include "sodiumx.h"

typedef struct xbe_launch_param
{
    char title[MAX_META_LEN];
    char title_id[MAX_META_LEN];
    char selected_path[256];
} launch_param_t;

bool dash_launcher_is_xbe(const char *file_path, char *title, char *title_id);
bool dash_launcher_is_iso(const char *file_path, char *title, char *title_id);

#define DASH_MAX_IMAGE_SLICES 8
typedef struct {
    char name[256];
    int slice;
} dash_image_part_t;

/* -1 for a non-image, 0 for standalone, otherwise 1 + the part number. */
int dash_launcher_image_slice(const char *name);
unsigned dash_launcher_image_parts(const char *path, dash_image_part_t *parts);

bool dash_launcher_is_launchable(const char *file_path);
void dash_launcher_go(const char *selected_path);
#ifdef __cplusplus
}
#endif

#endif
