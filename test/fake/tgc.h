/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef TEST_OPENIPC_TGC_H
#define TEST_OPENIPC_TGC_H
#include <stddef.h>

#define TGC_PATH_MAX 256
#define TG_PATH_CONFIG "."
char *tgc_join(char *, size_t, const char *, const char *);
int tgc_cfg_set(const char *, int, const char *const *, const char *const *, int *, char *, size_t);
#endif
