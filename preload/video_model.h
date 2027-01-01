/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef N3_OPENIPC_VIDEO_MODEL_H
#define N3_OPENIPC_VIDEO_MODEL_H
#include <stdbool.h>
#include "tg.h"

/* All calls are on the EW UI thread. */
void *openipc_background(void);
bool openipc_bind_video(const tg_host *host);
void openipc_video_state(bool receiving);
void openipc_video_rate(unsigned kbps, unsigned quality);
void openipc_unbind_video(void);
#endif
