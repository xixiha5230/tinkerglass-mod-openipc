/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef OPENIPC_DIAGNOSTICS_H
#define OPENIPC_DIAGNOSTICS_H
#include "build_mode.h"

#if OPENIPC_DEBUG
#define OPENIPC_INFO(host, ...) TG_LOG(host, TG_INFO, __VA_ARGS__)
#else
/* No argument evaluation, formatting, or log strings in release builds. */
#define OPENIPC_INFO(...) ((void)0)
#endif

/* Status changes are debug events. A failed operation still warrants a warning. */
#define OPENIPC_RESULT(host, ok, ...) do { \
    if (!(ok)) TG_LOG(host, TG_WARN, __VA_ARGS__); \
    else OPENIPC_INFO(host, __VA_ARGS__); \
} while (0)
#endif
