/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef OPENIPC_TUNE_WRITER_H
#define OPENIPC_TUNE_WRITER_H
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

/* The SDK's config lock and fsync can outlast the recorder's live-picture
 * timeout. The UI publishes a whole request, and the observer starts at
 * most one writer. Neither waits for storage while monitoring video. */
struct tune_writer {
    _Atomic uint64_t next;
    atomic_bool active;
    void (*write)(uint64_t);
    pthread_t thread;
    bool started; /* observer only */
};

static inline bool tune_writing(struct tune_writer *w)
{
    return atomic_load(&w->next) || atomic_load(&w->active);
}

static inline void *tune_drain(void *arg)
{
    struct tune_writer *w = arg;
    uint64_t request;
    while ((request = atomic_exchange(&w->next, 0))) w->write(request);
    atomic_store(&w->active, false);
    return NULL;
}

static inline void tune_flush(struct tune_writer *w)
{
    if (atomic_load(&w->active) || !atomic_load(&w->next)) return;
    if (w->started) pthread_join(w->thread, NULL);
    atomic_store(&w->active, true);
    w->started = pthread_create(&w->thread, NULL, tune_drain, w) == 0;
    if (!w->started) atomic_store(&w->active, false); /* retry next observation */
}

/* Only after the recorder has released the session. Finish a last edit
 * even when the previous worker was already returning as it arrived. */
static inline void tune_finish(struct tune_writer *w)
{
    if (w->started) pthread_join(w->thread, NULL);
    w->started = false;
    tune_drain(w);
}
#endif
