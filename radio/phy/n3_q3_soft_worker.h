/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef N3_Q3_SOFT_WORKER_H
#define N3_Q3_SOFT_WORKER_H

#include "n3_q3_soft_decode.h"
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#ifdef __ANDROID__
#include <stdlib.h>
#include <sys/resource.h>
#endif

/* The sole USB producer publishes one byte per job. Workers take one
 * slot at a time, so an idle core can pick up the next MPDU while a
 * noisy codeword is still iterating. Only ordered retirement is serial.
 * Neither the producer nor the WFB reader waits on the worker mutex. */
/* Keep the previous 32 pending slots plus room for 32 frames already at
 * USB and eight still in M7. A power of two also preserves slot numbers
 * when a 32-bit producer sequence wraps. No waiting for a batch to fill. */
enum { SOFT_DEPTH = 128, SOFT_THREADS = 2 };
#ifndef Q3_WORKER_CAPACITY
#define Q3_WORKER_CAPACITY SOFT_THREADS
#endif
_Static_assert(SOFT_DEPTH <= 256 && (SOFT_DEPTH & (SOFT_DEPTH - 1)) == 0,
               "use a byte token and keep slot indices stable across wrap");
#ifndef Q3_JOB_WORDS
#define Q3_JOB_WORDS Q3_SOFT_MAX_WORDS
#endif
typedef enum q3_decoded (*q3_frame_decoder)(const uint32_t *, unsigned, unsigned, uint8_t *);
struct q3_soft_worker;
struct q3_soft_lane {
    pthread_t thread;
    struct q3_soft_worker *worker;
    uint64_t jobs;
#ifdef __ANDROID__
    uint64_t cpu;
    int nice;
#endif
};
struct q3_soft_worker {
    struct q3_soft_lane lanes[Q3_WORKER_CAPACITY];
    pthread_mutex_t retire;
    unsigned workers;
    int wake[2];
    uint32_t head, tail, failed, peak;
    uint64_t decoded, ldpc_failed, invalid, pressure, total_us, max_us, max_wait_us;
    uint64_t out_of_order, wait_5ms, age_10ms, max_age_us;
#ifdef __ANDROID__
    uint64_t reader_cpu, decoder_cpu;
    int reader_nice, decoder_nice;
#endif
    n3_q3_emit_fn emit;
    void *context;
    struct q3_soft_job {
        uint64_t start;
        uint32_t length, flags, data[Q3_JOB_WORDS];
        q3_frame_decoder decode;
        uint8_t mpdu[N3_CP_CEVA_Q3_PHY_MPDU_BYTES];
        enum q3_decoded result;
        uint8_t ready, done;
    } jobs[SOFT_DEPTH];
};

static uint64_t soft_time(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
}

#ifdef __ANDROID__
static uint64_t soft_cpu_time(void)
{
    struct timespec t;
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t)) return 0;
    return (uint64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

/* The device has a short, finite M7 ring. Give the USB drain preference
 * over LDPC under contention. Stay on the normal time-sharing scheduler.
 * A denied priority change leaves the original scheduling policy intact. */
static int soft_priority(int requested)
{
    if (getenv("N3_LINK_DVR")) (void)setpriority(PRIO_PROCESS, 0, requested);
    return getpriority(PRIO_PROCESS, 0);
}
#endif

static uint32_t soft_failed(struct q3_soft_worker *w)
{
    return __atomic_load_n(&w->failed, __ATOMIC_ACQUIRE);
}

/* Under retire. The WFB pipe is nonblocking and accepts whole MPDUs
 * only. A failed packet still retires in place and cannot strand the
 * rest of its batch. Never let a later block reach FEC first. */
static int soft_retire(struct q3_soft_worker *w, unsigned slot,
                       uint64_t wait, uint64_t us)
{
    uint32_t tail = __atomic_load_n(&w->tail, __ATOMIC_RELAXED);
    w->total_us += us;
    if (us > w->max_us) w->max_us = us;
    if (wait > w->max_wait_us) w->max_wait_us = wait;
    w->wait_5ms += wait > 5000;
    w->out_of_order += slot != tail % SOFT_DEPTH;
    w->jobs[slot].done = 1;
    for (;;) {
        struct q3_soft_job *j = &w->jobs[tail % SOFT_DEPTH];
        if (!j->done) return 0;
        uint64_t age = soft_time() - j->start;
        if (age > w->max_age_us) w->max_age_us = age;
        w->age_10ms += age > 10000;
        if (j->result == SOFT_VALID) {
            int rc = w->emit(w->context, j->mpdu, j->length);
            if (rc < 0) return -1;
            if (rc) __atomic_fetch_add(&w->decoded, 1u, __ATOMIC_RELAXED);
            else ++w->pressure;
        } else if (j->result == SOFT_LDPC) ++w->ldpc_failed;
        else if (j->result == SOFT_INVALID) ++w->invalid;
        else return -1;
        j->done = 0;
        /* The USB producer may reuse this exact slot immediately. */
        __atomic_store_n(&w->tail, ++tail, __ATOMIC_RELEASE);
    }
}

static void *soft_run(void *arg)
{
    struct q3_soft_lane *lane = arg;
    struct q3_soft_worker *w = lane->worker;
#ifdef __ANDROID__
    lane->nice = soft_priority(-2);
    uint64_t cpu = soft_cpu_time();
#endif
    for (;;) {
        uint8_t slot;
        ssize_t n = read(w->wake[0], &slot, 1);
        if (n < 0 && errno == EINTR) continue;
        if (!n || soft_failed(w)) break;
        if (n != 1 || slot >= SOFT_DEPTH ||
            !__atomic_exchange_n(&w->jobs[slot].ready, 0, __ATOMIC_ACQUIRE)) {
            __atomic_store_n(&w->failed, 1u, __ATOMIC_RELEASE);
            break;
        }
        struct q3_soft_job *j = &w->jobs[slot];
        uint64_t now = soft_time(), wait = now - j->start;
        j->result = j->decode ? j->decode(j->data, j->length, j->flags, j->mpdu) :
                                 q3_decode_soft(j->data, j->length, j->mpdu);
        uint64_t us = soft_time() - now;
        ++lane->jobs;
        pthread_mutex_lock(&w->retire);
        if (!soft_failed(w) && soft_retire(w, slot, wait, us))
            __atomic_store_n(&w->failed, 1u, __ATOMIC_RELEASE);
        pthread_mutex_unlock(&w->retire);
    }
#ifdef __ANDROID__
    lane->cpu = soft_cpu_time() - cpu;
#endif
    return NULL;
}

static int soft_start_count(struct q3_soft_worker *w, n3_q3_emit_fn emit,
                            void *context, unsigned count)
{
    if (!count || count > Q3_WORKER_CAPACITY || !emit) return -1;
    memset(w, 0, sizeof *w);
    w->emit = emit;
    w->context = context;
    if (pthread_mutex_init(&w->retire, NULL)) return -1;
    if (pipe(w->wake)) {
        pthread_mutex_destroy(&w->retire);
        return -1;
    }
    if (!fcntl(w->wake[1], F_SETFL, O_NONBLOCK)) {
        for (unsigned i = 0; i < count; ++i) {
            struct q3_soft_lane *lane = &w->lanes[i];
            lane->worker = w;
            if (pthread_create(&lane->thread, NULL, soft_run, lane)) break;
            ++w->workers;
        }
    }
    /* Extra workers are optional. Retire packets in input order even with one worker. */
    if (!w->workers) {
        close(w->wake[0]);
        close(w->wake[1]);
        pthread_mutex_destroy(&w->retire);
        return -1;
    }
#ifdef __ANDROID__
    w->reader_nice = soft_priority(-5);
    w->reader_cpu = soft_cpu_time();
#endif
    return 0;
}

static int soft_start(struct q3_soft_worker *w, n3_q3_emit_fn emit, void *context)
{
    return soft_start_count(w, emit, context, SOFT_THREADS);
}

static int soft_submit_frame(void *ctx, const uint8_t *payload, uint32_t length,
                             unsigned words, unsigned flags, q3_frame_decoder decode)
{
    struct q3_soft_worker *w = ctx;
    if (!words || words > Q3_JOB_WORDS) return -1;
    if (soft_failed(w)) return 0;
    uint32_t head = __atomic_load_n(&w->head, __ATOMIC_RELAXED);
    uint32_t used = head - __atomic_load_n(&w->tail, __ATOMIC_ACQUIRE);
    if (used >= SOFT_DEPTH) return 0;
    if (used >= w->peak) w->peak = used + 1;
    uint8_t slot = (uint8_t)(head % SOFT_DEPTH);
    struct q3_soft_job *j = &w->jobs[slot];
    j->start = soft_time();
    j->length = length;
    j->flags = flags;
    j->decode = decode;
    memcpy(j->data, payload, 4u * words);
    __atomic_store_n(&j->ready, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&w->head, head + 1, __ATOMIC_RELEASE);
    ssize_t n;
    do {
        n = write(w->wake[1], &slot, 1);
    } while (n < 0 && errno == EINTR);
    if (n != 1) __atomic_store_n(&w->failed, 1u, __ATOMIC_RELEASE);
    return n == 1;
}

static int soft_submit(void *ctx, const uint8_t *payload, uint32_t length)
{
    return soft_submit_frame(ctx, payload, length, q3_soft_words(length), 0, NULL);
}

static int soft_finish(struct q3_soft_worker *w)
{
    close(w->wake[1]);
#ifdef __ANDROID__
    w->reader_cpu = soft_cpu_time() - w->reader_cpu;
#endif
    int rc = 0;
    for (unsigned i = 0; i < w->workers; ++i) {
        if (pthread_join(w->lanes[i].thread, NULL)) rc = -1;
#ifdef __ANDROID__
        w->decoder_cpu += w->lanes[i].cpu;
        w->decoder_nice = w->lanes[i].nice;
#endif
    }
    close(w->wake[0]);
    pthread_mutex_destroy(&w->retire);
    return rc || soft_failed(w) || w->head != w->tail ? -1 : 0;
}
#endif
