/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef TEST_OPENIPC_TG_H
#define TEST_OPENIPC_TG_H
#include <stdarg.h>
enum { TG_PATH_KIND_DATA = 2, TG_PATH_KIND_CONFIG = 3 };
typedef struct {
    const char *mod_id;
    int (*path)(int, const char *, char *, int);
    int (*cfg_get_many)(const char *, int, const char *const *, char *const *, int);
} tg_host;
enum { TG_INFO, TG_WARN };
static inline void test_log(const tg_host *host, int level, const char *format, ...)
{
    (void)host;
    (void)level;
    (void)format;
}
#define TG_LOG test_log
#endif
