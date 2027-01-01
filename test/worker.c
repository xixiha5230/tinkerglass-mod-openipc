/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include "n3_q3_soft_worker.h"

static struct q3_soft_worker worker;

static int emit(void *ctx, const uint8_t *bytes, uint32_t length)
{
    unsigned *calls = ctx;
    assert(length == 1 && bytes[0] == *calls);
    ++*calls;
    return bytes[0] == 1 ? 0 : 1; /* A full downstream pipe is non-fatal. */
}

static enum q3_decoded decode(const uint32_t *data, unsigned size, unsigned flags, uint8_t *out)
{
    assert(size == 1);
    *out = (uint8_t)*data;
    return (enum q3_decoded)flags;
}

int main(void)
{
    unsigned calls = 0;
    worker.emit = emit;
    worker.context = &calls;
    worker.jobs[0].length = worker.jobs[1].length = 1;
    worker.jobs[1].mpdu[0] = 1;
    assert(!soft_retire(&worker, 1) && !calls && !worker.tail);
    assert(!soft_retire(&worker, 0) && calls == 2 && worker.tail == 2);
    worker.jobs[2].result = SOFT_ERROR;
    assert(soft_retire(&worker, 2) == -1 && worker.tail == 2);

    /* Also exercise the actual queues, including rejected and invalid jobs. */
    calls = 0;
    assert(!soft_start(&worker, emit, &calls));
    assert(soft_submit(&worker, NULL, 0) == -1);
    const uint32_t values[] = {0, 8, 9, 1, 2};
    const unsigned outcomes[] = {SOFT_VALID, SOFT_LDPC, SOFT_INVALID, SOFT_VALID, SOFT_VALID};
    for (unsigned i = 0; i < sizeof values / sizeof *values; ++i)
        assert(soft_submit_frame(&worker, (const uint8_t *)&values[i], 1, 1, outcomes[i], decode) == 1);
    assert(!soft_finish(&worker) && calls == 3 && worker.tail == 5);
#if OPENIPC_DEBUG
    assert(worker.decoded == 2 && worker.pressure == 1 && worker.age.count == 5);
    assert(worker.ldpc_failed == 1 && worker.invalid == 1);
#endif
    return 0;
}
