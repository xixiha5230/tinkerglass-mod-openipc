/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "n3_live_au.h"
#include "timing.h"

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* Parse the prefix needed for format and parameter-set references.
 * The video decoder handles the remainder of each NAL unit. */
typedef struct {
    const uint8_t *p, *end;
    unsigned byte, left, zeros;
    int error;
} bits_t;

static uint32_t bits(bits_t *r, unsigned count)
{
    uint32_t value = 0;
    while (count--) {
        if (!r->left) {
            if (r->p == r->end) {
                r->error = 1;
                return 0;
            }
            if (r->zeros == 2 && *r->p == 3) {
                if (++r->p == r->end || *r->p > 3) {
                    r->error = 1;
                    return 0;
                }
                r->zeros = 0;
            }
            r->byte = *r->p++;
            r->zeros = r->byte ? 0 : r->zeros + 1;
            r->left = 8;
        }
        value = (value << 1) | ((r->byte >> --r->left) & 1u);
    }
    return value;
}

static unsigned ue(bits_t *r)
{
    unsigned n = 0;
    while (!bits(r, 1)) {
        if (r->error || ++n > 16) {
            r->error = 1;
            return 0;
        }
    }
    return (1u << n) - 1u + bits(r, n);
}

static int parse_sps(bits_t *r, unsigned vps, unsigned *id)
{
    if (bits(r, 4) != vps) return 0;
    const unsigned layers = bits(r, 3);
    if (layers > 6) return 0;
    bits(r, 1); /* temporal nesting */
    bits(r, 96); /* general profile, constraints and level */
    unsigned flags[6];
    for (unsigned i = 0; i < layers; ++i) flags[i] = bits(r, 2);
    if (layers) bits(r, 2 * (8 - layers));
    for (unsigned i = 0; i < layers; ++i) {
        if (flags[i] & 2) bits(r, 88);
        if (flags[i] & 1) bits(r, 8);
    }
    *id = ue(r);
    if (*id > 15 || ue(r) != 1) return 0; /* 4:2:0 */
    const unsigned width = ue(r);
    const unsigned height = ue(r);
    if (width != 1920 || height < 1080 || height > 1088) return 0;
    unsigned bottom = 0;
    if (bits(r, 1)) {
        if (ue(r) || ue(r) || ue(r)) return 0;
        bottom = ue(r);
    }
    return height == 1080 + 2 * bottom && !ue(r) && !ue(r) && !r->error;
}

/* Return the beginning of a 3- or 4-byte Annex-B prefix. */
static size_t prefix(const uint8_t *p, size_t at, size_t end)
{
    for (; at + 3 <= end; ++at) {
        if (p[at] || p[at + 1]) continue;
        if (p[at + 2] == 1 || (at + 4 <= end && !p[at + 2] && p[at + 3] == 1))
            return at;
    }
    return end;
}

/* Only retain the leading parameter sets of a validated random access unit. */
uint32_t nir_hevc_config_bytes(const uint8_t *data, uint32_t size)
{
    size_t at = 0;
    while (at + 4 < size) {
        size_t start = at + (data[at + 2] ? 3 : 4);
        unsigned type = data[start] >> 1;
        if (type < 32 || type > 34) break;
        at = prefix(data, start, size);
    }
    return (uint32_t)at;
}

int nir_live_hevc(const uint8_t *data, uint32_t size, int *irap)
{
    if (!data || !irap || !size || prefix(data, 0, size)) return 0;
    unsigned vps = 0, sps = 0, pps = 0, config = 0;
    int picture = -1;
    for (size_t at = 0; at < size; ) {
        const size_t start = at + (data[at + 2] ? 3 : 4);
        at = prefix(data, start, size);
        if (at - start < 3) return 0;
        const uint8_t *nal = data + start;
        if ((nal[0] & 0x81) || (nal[1] & 0xf8) || !(nal[1] & 7)) return 0;
        const unsigned type = nal[0] >> 1;
        bits_t r = {.p = nal + 2, .end = data + at};
        if (type >= 32 && type <= 34 && picture >= 0) return 0;
        if (type == 32) {
            if (at - start < 6) return 0;
            vps = bits(&r, 4);
            config = 1;
        } else if (type == 33) {
            if (!(config & 1) || !parse_sps(&r, vps, &sps)) return 0;
            config = 3;
        } else if (type == 34) {
            pps = ue(&r);
            if (!(config & 2) || pps > 63 || ue(&r) != sps) return 0;
            config = 7;
        } else if (type <= 31) {
            if (at - start < 4 || config != 7 || (type > 9 && type < 16) || type > 21) return 0;
            const int random_access = type >= 16;
            const unsigned first = bits(&r, 1);
            if (first != (picture < 0) || (!first && random_access != picture)) return 0;
            if (random_access) bits(&r, 1);
            if (ue(&r) != pps) return 0;
            picture = random_access;
        } else if (type > 40) {
            return 0;
        }
        if (r.error) return 0;
    }
    if (picture < 0) return 0;
    *irap = picture;
    return 1;
}

static int64_t monotonic_ms(void)
{
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t)) return -1;
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static int read_bytes(nir_live_t *s, uint8_t *data, uint32_t size, int64_t limit)
{
    uint32_t done = 0;
    while (done != size) {
        if (*s->stop || __atomic_load_n(&s->cancelled, __ATOMIC_RELAXED)) return NIR_LIVE_STOP;
        const int64_t now = monotonic_ms();
        if (now < 0) return NIR_LIVE_IO;
        if (now >= limit) return NIR_LIVE_TIMEOUT;
        struct pollfd p = {.fd = s->fd, .events = POLLIN};
        int wait_ms = (int)(limit - now);
        if (s->queue && wait_ms > 25) wait_ms = 25;
        const int ready = poll(&p, 1, wait_ms);
        if (ready == 0) continue;
        if (ready < 0 && errno == EINTR) continue;
        if (ready < 0 || (p.revents & (POLLERR | POLLNVAL))) return NIR_LIVE_IO;
        const ssize_t n = read(s->fd, data + done, size - done);
        if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (n < 0) return NIR_LIVE_IO;
        if (n == 0) return done ? NIR_LIVE_TRUNCATED : NIR_LIVE_OK;
        done += (uint32_t)n;
    }
    return NIR_LIVE_RECORD;
}

static int next_record(nir_live_t *s)
{
    const int64_t start = monotonic_ms();
    if (start < 0) return NIR_LIVE_IO;
    const int64_t end = start + s->record_ms;
    const int64_t limit = end < s->end_ms ? end : s->end_ms;
    uint8_t header[4];
    int result = read_bytes(s, header, 4, limit);
    if (result != NIR_LIVE_RECORD) return result;
    const uint32_t size = header[0] | ((uint32_t)header[1] << 8) |
        ((uint32_t)header[2] << 16) | ((uint32_t)header[3] << 24);
    if (!size || size > s->capacity) return NIR_LIVE_SIZE;
    result = read_bytes(s, s->data, size, limit);
    if (result != NIR_LIVE_RECORD)
        return result == NIR_LIVE_OK ? NIR_LIVE_TRUNCATED : result;
    if (!nir_live_hevc(s->data, size, &s->irap)) return NIR_LIVE_FORMAT;
    s->length = size;
#if OPENIPC_DEBUG
    s->records++;
    s->bytes += size;
#endif
    return NIR_LIVE_RECORD;
}

int nir_live_prime(nir_live_t *s, int fd, uint8_t *data, uint32_t capacity,
                   volatile sig_atomic_t *stop, int run_ms, int record_ms)
{
    const int64_t start = monotonic_ms();
    if (start < 0 || !s || fd < 0 || !data || !capacity || !stop ||
        run_ms <= 0 || record_ms <= 0) return NIR_LIVE_IO;
    *s = (nir_live_t){.fd = fd, .data = data, .capacity = capacity, .stop = stop,
                      .end_ms = start + run_ms, .record_ms = record_ms};
    const int result = next_record(s);
    if (result < 0) return result;
    if (!s->irap) return NIR_LIVE_NO_IRAP;
    return NIR_LIVE_OK;
}

/* A late WFB session can release several dozen AUs while the HAL starts.
 * Bound both allocations and queue depth. Only an independently verified
 * random access picture can replace an older group of pictures. */
enum { QUEUE_RECORDS = 32, QUEUE_BYTES = 2 * 1024 * 1024, TRIM_DEPTH = 6 };

struct live_record {
    uint8_t *data;
    uint32_t length;
    int irap;
#if OPENIPC_DEBUG
    uint64_t queued_at_us;
#endif
};

static struct live_record live_record_from(const nir_live_t *s, uint8_t *data)
{
    struct live_record record = {.data = data, .length = s->length, .irap = s->irap};
#if OPENIPC_DEBUG
    record.queued_at_us = timing_us();
#endif
    return record;
}

struct nir_live_queue {
    pthread_mutex_t lock;
    pthread_cond_t ready;
    pthread_t reader;
    struct live_record slots[QUEUE_RECORDS];
    unsigned head, count, bytes;
    int need_irap, result;
};


static struct live_record take_record(struct nir_live_queue *q)
{
    struct live_record record = q->slots[q->head];
    q->head = (q->head + 1) % QUEUE_RECORDS;
    --q->count;
    q->bytes -= record.length;
    return record;
}

static int queue_record(nir_live_t *s)
{
    struct nir_live_queue *q = s->queue;
    if (s->length > QUEUE_BYTES) return NIR_LIVE_SIZE;
    if (s->irap) {
        if (q->need_irap || q->count >= TRIM_DEPTH || s->length > QUEUE_BYTES - q->bytes) {
#if OPENIPC_DEBUG
            s->trimmed += q->count;
#endif
            while (q->count) free(take_record(q).data);
        }
        q->need_irap = 0;
    } else if (q->need_irap || q->count == QUEUE_RECORDS || s->length > QUEUE_BYTES - q->bytes) {
        q->need_irap = 1;
#if OPENIPC_DEBUG
        ++s->trimmed;
#endif
        return NIR_LIVE_OK;
    }
    uint8_t *data = malloc(s->length);
    if (!data) return NIR_LIVE_IO;
    memcpy(data, s->data, s->length);
    q->slots[(q->head + q->count) % QUEUE_RECORDS] =
        live_record_from(s, data);
    ++q->count;
    q->bytes += s->length;
#if OPENIPC_DEBUG
    if (s->peak_records < q->count) s->peak_records = q->count;
    if (s->peak_bytes < q->bytes) s->peak_bytes = q->bytes;
#endif
    return NIR_LIVE_OK;
}

static void *read_ahead(void *context)
{
    nir_live_t *s = context;
    struct nir_live_queue *q = s->queue;
    int status = NIR_LIVE_RECORD;
    while (status == NIR_LIVE_RECORD) {
        pthread_mutex_lock(&q->lock);
        status = queue_record(s);
        pthread_cond_signal(&q->ready);
        pthread_mutex_unlock(&q->lock);
        if (status != NIR_LIVE_OK) break;
        s->length = 0;
        status = next_record(s);
    }
    pthread_mutex_lock(&q->lock);
    q->result = status;
    pthread_cond_signal(&q->ready);
    pthread_mutex_unlock(&q->lock);
    return NULL;
}

int nir_live_prefetch(nir_live_t *s)
{
    if (!s || s->queue || !s->length || !s->irap) return NIR_LIVE_NO_IRAP;
    struct nir_live_queue *q = calloc(1, sizeof(*q));
    if (!q) return NIR_LIVE_IO;
    if (pthread_mutex_init(&q->lock, NULL)) goto release;
    if (pthread_cond_init(&q->ready, NULL)) goto destroy_mutex;
    q->result = NIR_LIVE_RECORD;
    s->queue = q;
    if (!pthread_create(&q->reader, NULL, read_ahead, s)) return NIR_LIVE_OK;
    s->queue = NULL;
    pthread_cond_destroy(&q->ready);
destroy_mutex:
    pthread_mutex_destroy(&q->lock);
release:
    free(q);
    return NIR_LIVE_IO;
}

static int deliver(nir_live_t *s, nir_live_sink sink, void *ctx,
                   struct live_record record, int *synced)
{
    if (*s->stop) return NIR_LIVE_STOP;
    const int64_t now = monotonic_ms();
    if (now < 0) return NIR_LIVE_IO;
    if (now >= s->end_ms) return NIR_LIVE_TIMEOUT;
    if (!*synced && !record.irap) {
#if OPENIPC_DEBUG
        ++s->skipped;
#endif
        return NIR_LIVE_OK;
    }
    int result = sink(ctx, record.data, record.length);
    if (result < 0) return NIR_LIVE_SINK_ERROR;
    if (result > 0) {
#if OPENIPC_DEBUG
        ++s->busy;
#endif
        *synced = 0;
    } else {
#if OPENIPC_DEBUG
        if (!*synced) ++s->restarts;
#endif
        *synced = 1;
        ++s->delivered;
    }
    return NIR_LIVE_OK;
}

static int drain_queue(nir_live_t *s, nir_live_sink sink, void *ctx)
{
    struct nir_live_queue *q = s->queue;
    int synced = 1;
    int result = sink ? NIR_LIVE_OK : NIR_LIVE_SINK_ERROR;
    while (result == NIR_LIVE_OK) {
        pthread_mutex_lock(&q->lock);
        while (!q->count && q->result == NIR_LIVE_RECORD)
            pthread_cond_wait(&q->ready, &q->lock);
        if (!q->count || q->result < 0) {
            result = q->result;
            pthread_mutex_unlock(&q->lock);
            break;
        }
        struct live_record record = take_record(q);
        s->queued_after = q->count;
#if OPENIPC_DEBUG
        s->queued_at_us = record.queued_at_us;
#endif
        pthread_mutex_unlock(&q->lock);
        result = deliver(s, sink, ctx, record, &synced);
        free(record.data);
    }
    __atomic_store_n(&s->cancelled, 1, __ATOMIC_RELAXED);
    pthread_join(q->reader, NULL);
#if OPENIPC_DEBUG
    s->skipped += s->trimmed;
#endif
    while (q->count) free(take_record(q).data);
    pthread_cond_destroy(&q->ready);
    pthread_mutex_destroy(&q->lock);
    free(q);
    s->queue = NULL;
    return result == NIR_LIVE_OK && !s->delivered ? NIR_LIVE_SINK_ERROR : result;
}

int nir_live_drain(nir_live_t *s, nir_live_sink sink, void *ctx)
{
    if (s && s->queue) return drain_queue(s, sink, ctx);
    if (!s || !s->length || !s->irap || !sink) return NIR_LIVE_NO_IRAP;
    int synced = 1;
    do {
        int result = deliver(s, sink, ctx, live_record_from(s, s->data),
                             &synced);
        if (result) return result;
        s->length = 0;
        const int next = next_record(s);
        if (next != NIR_LIVE_RECORD)
            return next == NIR_LIVE_OK && !s->delivered ? NIR_LIVE_SINK_ERROR : next;
    } while (1);
}
