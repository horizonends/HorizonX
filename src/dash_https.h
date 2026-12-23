// SPDX-License-Identifier: MIT
// HTTPS GET for HorizonX update checks.

#ifndef DASH_HTTPS_H
#define DASH_HTTPS_H

#include <stddef.h>
#include <stdbool.h>

typedef struct {
    int status;
    char *body;
    size_t body_len;
} dash_https_response_t;

typedef void (*dash_https_progress_cb)(size_t got, size_t total, void *user);

bool dash_https_get_mem(const char *url, size_t max_bytes, dash_https_response_t *out,
                        char *err, size_t err_len);
bool dash_https_get_file(const char *url, const char *path, size_t max_bytes, size_t *written,
                         dash_https_progress_cb progress, void *progress_user,
                         char *err, size_t err_len);
void dash_https_response_free(dash_https_response_t *resp);

#endif
