/* SPDX-License-Identifier: AGPL-3.0-or-later */
#define _GNU_SOURCE
#include <assert.h>
#include "find_gate.h"

static struct find_input live(uint64_t now, uint64_t since)
{
    return (struct find_input) {
        .manager=1, .viewer=100, .since=since, .picture=now, .now=now,
        .permitted=true, .fpv=true, .openipc=true, .stream=PANEL_STREAM, .state=REC_IDLE
    };
}

static void qualify(struct find_lease *l, struct find_input s)
{
    uint64_t end = s.now;
    for (s.now = end - FIND_STABLE_MS; s.now < end; s.now += 250) {
        s.picture = s.now;
        assert(find_step(l, s) == FIND_NONE);
    }
    s.picture = s.now;
    assert(find_step(l, s) == FIND_BEGIN);
}

int main(void)
{
    struct find_input s = live(3000, 1000), t;
    struct find_lease l = {0};
    assert(!find_step(&l, s)); /* a single old timestamp is not sufficient */
    t = live(4750, 1000);
    assert(!find_step(&l, t)); /* observer stalled */
    for (unsigned i = 0; i < 7; ++i) {
        t.now = t.picture = t.now + 250;
        assert(!find_step(&l, t));
    }
    t.now = t.picture = t.now + 250;
    t.fpv = false;
    assert(!find_step(&l, t));
    t.fpv = true;
    assert(!find_step(&l, t)); /* returning to FPV requires fresh evidence */
    t.now = t.picture = 8750;
    qualify(&l, t);
    t.manager++;
    assert(!find_step(&l, t));
    l = (struct find_lease){0};
    qualify(&l, s);
    t = s; t.permitted = false; assert(!find_step(&l, t));
    t = s; t.openipc = false; assert(!find_step(&l, t));
    t = s; t.picture--; assert(!find_step(&l, t));
    t = s; t.now += PICTURE_GAP_MS; assert(!find_step(&l, t));
    t = s; t.since = t.viewer - 1; assert(!find_step(&l, t));
    t = s; t.fpv = false; assert(!find_step(&l, t));
    t = s; t.playback = true; assert(!find_step(&l, t));
    t = s; t.stream = 0; assert(!find_step(&l, t));
    t = s; t.manager = 0; assert(!find_step(&l, t));
    t = s; t.state = REC_RUNNING;
    assert(!find_step(&l, t) && !find_live_source(&l, t, true));
    t.openipc = false;
    assert(!find_step(&l, t)); /* cannot end somebody else's recording */

    find_ack(&l, s, FIND_BEGIN, -1);
    assert(!l.owned && !find_step(&l, s));
    s = live(8000, 6000);
    qualify(&l, s);
    find_ack(&l, s, FIND_BEGIN, 0);
    t = s; t.state = REC_RUNNING;
    assert(find_live_source(&l, t, true));
    assert(!find_live_source(&l, t, false)); /* explicit stop */
    struct find_lease other = l;
    find_release_to_stock(&other, t.manager + 1);
    assert(other.owned);
    find_release_to_stock(&other, t.manager);
    assert(!other.owned && !find_live_source(&other, t, true));
    t.playback = true;
    assert(!find_step(&other, t)); /* a new ID 1 is not ours */
    t.playback = false;
    t.state = REC_IDLE;
    assert(!find_step(&other, t));
    t.state = REC_RUNNING;
    t.fpv = false; assert(!find_live_source(&l, t, true));
    t.fpv = true; t.openipc = false; assert(!find_live_source(&l, t, true));
    t.openipc = true; t.permitted = false; assert(!find_live_source(&l, t, true));
    t.permitted = true; t.manager++; assert(!find_live_source(&l, t, true));
    t = s; t.state = REC_RUNNING; t.now += PICTURE_GAP_MS;
    assert(!find_live_source(&l, t, true)); /* no observer heartbeat */
    s.state = REC_STARTING;
    assert(!find_step(&l, s));
    t = s; t.playback = true; assert(!find_step(&l, t));
    s.state = REC_RUNNING;
    assert(!find_live_source(&l, s, true) && find_step(&l, s) == FIND_END);
    find_ack(&l, s, FIND_END, -1);
    s.now += FIND_STOP_RETRY_MS-1;
    assert(!find_step(&l, s));
    s.now++;
    assert(find_step(&l, s) == FIND_END);
    find_ack(&l, s, FIND_END, 0);
    assert(!l.owned);
    s = live(15000, 6000);
    assert(!find_step(&l, s)); /* a replay cannot re-arm the old run */

    s = live(21000, 18000);
    qualify(&l, s);
    find_ack(&l, s, FIND_BEGIN, 0);
    s.state = REC_RUNNING;
    assert(!find_step(&l, s));
    s.manager = 2;
    assert(!find_step(&l, s) && !l.owned);

    s = live(UINT64_C(0x100001000), UINT64_C(0xfffffffe));
    qualify(&l, s);
    find_ack(&l, s, FIND_BEGIN, 0);
    s.state = REC_RUNNING;
    s.since++;
    assert(!find_live_source(&l, s, true));
    assert(find_step(&l, s) == FIND_END); /* a missed gap is still a gap */
    return 0;
}
