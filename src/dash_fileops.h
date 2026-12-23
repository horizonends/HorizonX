// SPDX-License-Identifier: MIT
// Filesystem helpers for the HorizonX file manager.

#ifndef _DASH_FILEOPS_H
#define _DASH_FILEOPS_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stddef.h>

#define DASH_FS_OK 0
#define DASH_FS_WARN 1
#define DASH_FS_BLOCK 2

bool dash_fs_join(char *out, size_t out_len, const char *dir, const char *name);
bool dash_fs_parent(const char *path, char *out, size_t out_len);
bool dash_fs_is_root(const char *path);
bool dash_fs_is_drive_root(const char *path);
const char *dash_fs_basename(const char *path);
bool dash_fs_exists(const char *path);
bool dash_fs_is_dir(const char *path);
bool dash_fs_matches_size(const char *path, unsigned long long size);
bool dash_fs_valid_name(const char *name);
int dash_fs_protect_level(const char *path);
bool dash_fs_disjoint(const char *src, const char *dst);
typedef enum {
    DASH_TRANSFER_FAILED,
    DASH_TRANSFER_OK,
    DASH_TRANSFER_RECOVER,
    DASH_TRANSFER_BACKUP,
    DASH_TRANSFER_SOURCE_REMAINS
} dash_transfer_result_t;

/* recovery must hold DASH_MAX_PATH bytes. It names the original destination
 * when rollback or removal of the old copy needs manual attention. */
dash_transfer_result_t dash_fs_transfer(const char *src, const char *dst, bool move, bool replace,
                                        char *recovery);
bool dash_fs_copy(const char *src, const char *dst);
bool dash_fs_move(const char *src, const char *dst);
bool dash_fs_delete(const char *path);
bool dash_fs_mkdir(const char *path);
bool dash_fs_running_path(char *out, size_t out_len);
bool dash_fs_rename(const char *path, const char *new_name, char *out_path, size_t out_len);

#ifdef __cplusplus
}
#endif

#endif
