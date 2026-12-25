// SPDX-License-Identifier: MIT
#ifndef DASH_RESTORE_H
#define DASH_RESTORE_H

#include "dash_backup.h"

#define RESTORE_PATH_SIZE 256

typedef enum {
    RESTORE_OK,
    RESTORE_FAILED,
    RESTORE_RECOVERY_NEEDED
} restore_result_t;

/* Reserve the save files on the UI thread before starting a restore worker. */
bool dash_backup_begin_restore(void);
void dash_backup_end_restore(restore_result_t result);

/* Stop waiting for network data when the dashboard is shutting down. */
void dash_restore_stop(void);

/* Call before scanning saves at startup, even when the server is offline. */
bool dash_restore_recover(void);

/* Receive one RESTORE response. The caller owns the socket and serializes restores. */
restore_result_t dash_restore_receive(BK_SOCKET_TYPE fd, const char *title_id,
                                      char failed_path[RESTORE_PATH_SIZE]);

#endif
