// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <atomic>
#include <cstdarg>
#include <cstdio>

namespace n3_wfb_log {

inline void rate_limited_error(const char *format, ...)
{
    static std::atomic<unsigned int> seen{0};
    if (seen.fetch_add(1) >= 20U) {
        return;
    }

    std::fputs("wfb-ng [E] ", stderr);
    va_list args;
    va_start(args, format);
    std::vfprintf(stderr, format, args);
    va_end(args);
    std::fputc('\n', stderr);
    std::fflush(stderr);
}

}  // namespace n3_wfb_log

#define WFB_ERR(...) n3_wfb_log::rate_limited_error(__VA_ARGS__)
#define WFB_INFO(...) ((void)0)
#define WFB_DBG(...) ((void)0)
#define ANDROID_IPC_MSG(...) ((void)0)
#define IPC_MSG(...) ((void)0)
#define IPC_MSG_SEND() ((void)0)
