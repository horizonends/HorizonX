// SPDX-License-Identifier: MIT
// Dashboard language packs. Missing strings fall back to English.

#ifndef DASH_LANG_H
#define DASH_LANG_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void dash_lang_init(void);
const char *dash_tr(const char *key);
int dash_lang_count(void);
const char *dash_lang_label(int index);
uint8_t *dash_lang_index_ptr(void);
void dash_lang_save(void);

#ifdef __cplusplus
}
#endif

#endif
