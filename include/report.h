/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef OPENIPC_REPORT_H
#define OPENIPC_REPORT_H
#include "build_mode.h"
#if OPENIPC_DEBUG
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <unistd.h>

/* One summary at shutdown, plus the previous one. No per-frame writes,
 * keys, packet contents, media, or paths provided by the camera. */
static inline void openipc_summary(int dir, const char *name, const char *format, ...)
    __attribute__((format(printf, 3, 4)));
static inline void openipc_summary(int dir, const char *name, const char *format, ...)
{
    char tmp[64], old[64], text[768];
    va_list args;
    va_start(args, format);
    int size = vsnprintf(text, sizeof text, format, args);
    va_end(args);
    if (size <= 0 || (size_t)size >= sizeof text) return;
    snprintf(tmp, sizeof tmp, ".%s.tmp", name);
    snprintf(old, sizeof old, "%s.1", name);
    unlinkat(dir, tmp, 0);
    int fd = openat(dir, tmp, O_CREAT | O_EXCL | O_WRONLY | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return;
    int ok = write(fd, text, size) == size;
    if (close(fd) == 0 && ok) {
        (void)renameat(dir, name, dir, old);
        if (renameat(dir, tmp, dir, name) == 0) return;
    }
    unlinkat(dir, tmp, 0);
}
#endif
#endif
