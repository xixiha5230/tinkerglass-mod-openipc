/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef N3_TG_VIEW_H
#define N3_TG_VIEW_H

#include "video_link.h"
#include <pthread.h>
#include <stdatomic.h>

/* A single pipe carries sampled VIDEO0 progress, never the pictures. The
 * display worker can report loss even if the input reader is blocked. */
struct tg_view {
    int menu, renderer, pipefd[2];
    pthread_t worker;
    atomic_bool failed;
    atomic_uint_fast64_t latch_us;
    bool (*notify)(bool);
};

bool tg_menu_healthy(int pid);
bool tg_view_start(struct tg_view *v, int menu);
bool tg_view_sample(struct tg_view *v, struct video_progress progress);
void tg_view_stop(struct tg_view *v);
#endif
