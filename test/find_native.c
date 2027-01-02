/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Native entry points with in-memory recorder state. No video or files. */
#define _GNU_SOURCE
#define _DEFAULT_SOURCE
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <string.h>
#include "session.h"

static uint64_t now = 10000;
static uint64_t mock_clock(void) { return now; }
#define session_ms mock_clock
#include "../preload/find.c"

static unsigned char object[1];
static void *current = object;
static int state = REC_IDLE, starts, ends;
static int source = PANEL_STREAM;
static bool visible = true, playback, nested_stop;
static struct meter_sample scan = {.token = 42};

bool openipc_record_live(void) { return visible; }
int openipc_record_source(void) { return source; }
uint64_t openipc_playback_ticket(void) { return playback ? PB_OPENING : PB_LIVE; }
static int by_id(void *p, int id)
{
    assert(p == current && id == BG_RECORD);
    return state;
}
static int start(void *p)
{
    assert(p == current && state == REC_IDLE && !playback && visible && scan.clean);
    ++starts;
    state = REC_RUNNING;
    if (nested_stop) STOP_BG(p);
    return 0;
}
static int stop(void *p)
{
    assert(p == current && state == REC_RUNNING);
    ++ends;
    state = REC_IDLE;
    return 0;
}
static void *tg_sym(const char *name)
{
    if (strstr(name, "mInstance")) return &current;
    if (strstr(name, "getRecordStateByID")) return by_id;
    if (strstr(name, "startBgRecord")) return start;
    if (strstr(name, "bgRecTask")) return object;
    return NULL;
}
static void *tg_sym_next(const char *name, void *self)
{
    assert(!strcmp(name, STOP_NAME) && self == STOP_BG);
    return stop;
}
static void frames(unsigned n)
{
    for (unsigned i = 0; i < n; ++i) {
        now += 250;
        meter_advance(&scan, 42, now);
        scan.clean = 1;
        openipc_find_step(scan, true);
    }
}

/* The scheduler can run just before the next observer update. Exercise
 * their relative phase over several minutes with a 117 ms scanout poll. */
static void continuous(void)
{
    struct meter_sample published = scan;
    uint64_t begin = now;
    for (unsigned t = 1; t <= 180000; ++t) {
        now = begin + t;
        if (t % 117 == 0) {
            meter_advance(&scan, 42, now);
            scan.clean = 1;
            if (now - published.at >= PICTURE_POST_MS) published = scan;
        }
        if (t % OBSERVER_MS == OBSERVER_MS - 1)
            assert(!request_stop(current, bg.source_check) && openipc_find_owned());
        if (t % OBSERVER_MS == 0) openipc_find_step(published, true);
    }
}

int main(int argc, char **argv)
{
    bool legacy = argc == 2 && !strcmp(argv[1], "0900");
    assert(argc == 1 || legacy);
    uintptr_t expected = (uintptr_t)object + (legacy ? 0x4bc : 0x4dc);
    uintptr_t other = (uintptr_t)object + (legacy ? 0x4dc : 0x4bc);
    state = REC_RUNNING;
    assert(STOP_BG(current) == 0 && ends == 1);
    openipc_find_prepare(NULL, N3_UNKNOWN);
    assert(!atomic_load(&available));
    openipc_find_prepare(NULL, legacy ? N3_0900 : N3_1500);
    assert(bg.source_check == expected);
    visible = false;
    frames(12);
    assert(!starts); /* cannot start without confirmed pictures */
    visible = true;
    frames(9);
    assert(starts == 1 && openipc_find_owned());
    assert(!request_stop(current, bg.source_check) && ends == 1);
    continuous();
    assert(!request_stop(current, other) && ends == 2 && !openipc_find_owned());
    frames(12);
    assert(starts == 1); /* explicit stop survives ongoing frames */
    now += 1000;
    frames(2);
    openipc_find_step(scan, false);
    now += 500;
    frames(8);
    assert(starts == 1); /* brief reconnect cannot replace the previous clip */
    frames(1);
    assert(starts == 2);
    now += VIDEO_GAP_MS;
    assert(!request_stop(current, bg.source_check) && ends == 3);
    frames(10);
    assert(starts == 3);
    playback = true;
    openipc_find_step(scan, false);
    assert(ends == 4 && !openipc_find_owned());
    playback = false;
    now += 500;
    nested_stop = true;
    frames(22); /* an explicit stop inside start must also prevent retries */
    assert(starts == 4 && ends == 5 && !openipc_find_owned());

    /* No UI page flag is read. The stock task observes the same
     * owner across menus. Only loss of the actual video closes it. */
    nested_stop = false;
    now += 500;
    frames(9);
    uint64_t before = scan.since;
    frames(160);
    assert(starts == 5 && ends == 5 && openipc_find_owned());
    assert(!request_stop(current, bg.source_check) && ends == 5);
    assert(scan.since == before && openipc_find_owned());
    now += PICTURE_GAP_MS;
    openipc_find_step(scan, true);
    assert(!request_stop(current, bg.source_check));
    frames(4);
    assert(scan.since != before && starts == 5 && ends == 5);
    visible = false;
    now += VIDEO_GAP_MS;
    openipc_find_step(scan, false);
    assert(starts == 5 && ends == 6 && !openipc_find_owned());
    now += 45000;
    visible = true;
    frames(5);
    assert(starts == 5 && ends == 6); /* short reconnect preserves clip */
    /* A second dropout must discard the partial qualification period.
     * With the same viewer, require two fresh seconds before starting
     * exactly once, then drain before the stock player takes over. */
    visible = false;
    now += VIDEO_GAP_MS;
    openipc_find_step(scan, false);
    now += 33000;
    visible = true;
    frames(8);
    assert(starts == 5 && ends == 6);
    frames(1);
    assert(starts == 6 && openipc_find_owned());
    frames(50);
    assert(starts == 6 && ends == 6);
    playback = true;
    openipc_find_step(scan, false);
    assert(!openipc_find_owned() && ends == 7 && state == REC_IDLE);
    frames(12);
    assert(starts == 6 && ends == 7);
    /* The same stock task must also keep a camera-only recording
     * alive across UI changes and give it up for playback. */
    playback = false;
    source = WIRELESS_STREAM;
    now += VIDEO_GAP_MS;
    frames(9);
    assert(starts == 7 && ends == 7 && openipc_find_owned());
    continuous();
    assert(starts == 7 && ends == 7 && openipc_find_owned());
    playback = true;
    openipc_find_step(scan, false);
    assert(!openipc_find_owned() && state == REC_IDLE && ends == 8);
    return 0;
}
