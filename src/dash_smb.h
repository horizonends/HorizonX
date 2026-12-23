// SPDX-License-Identifier: MIT
// SMB1 network library. Settings store the share, and Network titles
// are cached locally before launch.

#ifndef DASH_SMB_H
#define DASH_SMB_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DASH_SMB_BUF_SIZE 64

void dash_smb_init(void);
bool dash_smb_save(void); /* true if the Network page needs a rescan */
char *dash_smb_server_buf(void);
char *dash_smb_share_buf(void);
char *dash_smb_user_buf(void);
char *dash_smb_password_buf(void);
int dash_smb_buf_size(void);
const char *dash_smb_status(void);
bool dash_smb_scan(void);
bool dash_smb_is_cache_path(const char *path);
bool dash_smb_prepare_launch(const char *path, char *err, size_t err_len);

#ifdef __cplusplus
}
#endif

#endif
