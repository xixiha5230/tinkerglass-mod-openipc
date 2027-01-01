/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <assert.h>
#include "record_gate.h"
#include "record_rate.h"

static int reads;
static int sample(void *handle, struct panel_params *p)
{
    assert(handle == &reads && p->mask == 64 && p->id <= 1 && !p->num && !p->den);
    if (++reads == 1) { p->num = 50u << 16; p->den = 1u << 16; }
    if (reads == 2) { p->num = 60000; p->den = 1001; }
    if (reads == 3) { p->num = UINT32_MAX; p->den = 1; }
    if (reads == 4) { p->num = 1; p->den = 0; }
    if (reads == 5) { p->num = 60; p->den = 1; p->id = 5; }
    return reads == 6 ? -1 : 0;
}

int main(void)
{
    assert(!panel_rate(NULL, 0, sample) && !panel_rate(&reads, 2, sample) && !reads);
    assert(panel_rate(&reads, 0, sample) == 50000);
    assert(panel_rate(&reads, 1, sample) == 59940);
    for (int i = 0; i < 4; ++i) assert(!panel_rate(&reads, 0, sample));
    struct rec_lease l = {0};
    struct rec_sample s = {.manager = 1, .id = NORMAL_RECORD, .stream = PANEL_STREAM, .state = REC_IDLE,
                           .media_ok = true, .frames = true};
    assert(rec_feedback(&l, s) == REC_READY);
    /* Selecting a source, fresh frames and a mounted SD never start a clip. */
    assert(rec_decide(&l, s, REC_NONE, 1) == REC_NONE);
    for (int n = 0; n != 10; ++n) {
        struct rec_sample bad = s;
        if (n == 0) bad.id = 1;
        if (n == 1) bad.frames = false;
        if (n == 2) bad.media_ok = false;
        if (n == 3) bad.stream = 0;
        if (n == 4) bad.stream = -1;
        if (n == 5) bad.state = REC_UNKNOWN;
        if (n == 6) bad.state = REC_RUNNING;
        if (n == 7) bad.state = REC_STARTING;
        if (n == 8) bad.state = REC_STOPPING;
        if (n == 9) bad.manager = 0;
        assert(rec_feedback(&l, bad) == REC_UNAVAILABLE);
        assert(rec_decide(&l, bad, REC_BEGIN, 2) == REC_NONE);
        assert(rec_decide(&l, bad, REC_END, 3) == REC_NONE);
        assert(!l.owned);
    }
    assert(rec_decide(&l, s, REC_BEGIN, 4) == REC_BEGIN);
    rec_ack(&l, s.manager, REC_BEGIN, -1, 4);
    assert(!l.owned);
    rec_ack(&l, s.manager, REC_BEGIN, 0, 5);
    assert(rec_feedback(&l, s) == REC_PENDING);
    assert(rec_decide(&l, s, REC_BEGIN, 6) == REC_NONE);
    s.state = REC_STARTING;
    s.frames = false;
    assert(rec_decide(&l, s, REC_NONE, 7) == REC_NONE);
    s.frames = true;
    s.state = REC_RUNNING;
    assert(rec_decide(&l, s, REC_NONE, 8) == REC_END);
    rec_ack(&l, s.manager, REC_END, -1, 8);
    assert(rec_decide(&l, s, REC_NONE, 9) == REC_NONE);
    assert(rec_decide(&l, s, REC_NONE, 758) == REC_END);
    rec_ack(&l, s.manager, REC_END, 0, 758);
    assert(!l.owned && rec_decide(&l, s, REC_NONE, 759) == REC_NONE);
    /* End by user, signal loss, sharing, source change or forced shutdown. */
    for (int n = 0; n != 4; ++n) {
        struct rec_sample active = s;
        rec_ack(&l, s.manager, REC_BEGIN, 0, 900);
        assert(rec_decide(&l, active, REC_NONE, 1000) == REC_NONE);
        assert(rec_feedback(&l, active) == REC_ACTIVE);
        if (n == 1) active.frames = false;
        if (n == 2) active.media_ok = false;
        if (n == 3) active.stream = 0;
        assert(rec_decide(&l, active, n ? REC_NONE : REC_END, 1100) == REC_END);
        rec_ack(&l, s.manager, REC_END, 0, 1101);
    }
    rec_ack(&l, s.manager, REC_BEGIN, 0, 1200);
    s.id = 1; /* the background recorder can never be the target of a stop */
    assert(rec_decide(&l, s, REC_END, 1201) == REC_NONE && !l.owned);
    s.id = 0;
    s.state = REC_IDLE;
    rec_ack(&l, s.manager, REC_BEGIN, 0, 1500);
    assert(rec_decide(&l, s, REC_NONE, 6500) == REC_NONE && !l.owned);
    s.state = REC_RUNNING;
    assert(rec_decide(&l, s, REC_END, 6501) == REC_NONE);
    /* A replacement service can also report ID 0 RUNNING. It cannot
     * receive a stop command inherited from the previous instance. */
    rec_ack(&l, s.manager, REC_BEGIN, 0, 6600);
    rec_ack(&l, s.manager + 1, REC_END, 0, 6610);
    assert(l.owned);
    s.manager++;
    assert(rec_decide(&l, s, REC_END, 6700) == REC_NONE && !l.owned);
    return 0;
}
