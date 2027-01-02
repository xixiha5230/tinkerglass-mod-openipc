/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Native picker callbacks. No real aircraft selection or media operations. */
#include <assert.h>
#include "../preload/return.c"

static unsigned char model[0x280];
static int box, model_refs, box_refs, confirms, cancels, requests, errors, dismissals;
static bool selected, busy, withdrawing, reject;
bool openipc_selected(void) { return selected; }
bool openipc_aircraft_busy(void) { return busy; }
bool openipc_returning(void) { return withdrawing; }
bool openipc_forward_choice(bool ready) { (void)ready; return false; }
bool openipc_request_return(void)
{
    ++requests;
    return withdrawing = !reject;
}
void openipc_return_failed(void) { ++errors; }
void openipc_dismiss_menu(void) { ++dismissals; }
static void put(size_t off, int v) { memcpy(model + off, &v, sizeof v); }
static void hold(void *o)
{
    if (o == model) ++model_refs;
    else { assert(o == &box); ++box_refs; }
}
static void drop(void *o)
{
    if (o == model) assert(--model_refs == 0);
    else { assert(o == &box); assert(--box_refs == 0); }
}
static void answer(void *self, void *dialog)
{
    assert(self == model && dialog == &box);
    if (box == 1) ++confirms;
    else ++cancels;
}
static int choice(void *o) { assert(o == &box); return box; }
static void *tg_sym_next(const char *name, void *current)
{
    assert(!strcmp(name, "DuStatusMenuUavSwitchDataSource_onCommit") && current == COMMIT);
    return answer;
}
static void *tg_sym(const char *name)
{
    if (!strcmp(name, "MxMessageBoxMessageBox_OnGetSelectedButtonIndex")) return choice;
    if (!strcmp(name, "EwLockObject")) return hold;
    if (!strcmp(name, "EwUnlockObject")) return drop;
    assert(0);
    return NULL;
}

int main(void)
{
    /* A stale queue entry cannot release the next aircraft selection. */
    assert(return_step(100, 0, 200, 201, true, false) == RETURN_WAIT);
    assert(return_step(100, 99, 200, 201, true, false) == RETURN_WAIT);
    assert(return_step(100, 100, 99, 201, true, false) == RETURN_WAIT);
    assert(return_step(100, 100, 200, 199, true, false) == RETURN_WAIT);
    assert(return_step(100, 100, 200, 950, true, false) == RETURN_WAIT);
    assert(return_step(100, 100, 200, 202, false, false) == RETURN_WAIT);
    assert(return_step(100, 100, 200, 203, true, true) == RETURN_ABORT);
    assert(return_step(100, 100, 12050, 12100, true, false) == RETURN_ABORT);
    assert(return_step(100, 100, 200, 949, true, false) == RETURN_COMMIT);

    /* A running stock service can precede both video release and the
     * old picker returning to stock. A transient release is insufficient. */
    struct input_ready r = {0};
    assert(acquire_step(&r, 100, 200, 201, false, false) == RETURN_WAIT);
    assert(acquire_step(&r, 100, 300, 301, true, false) == RETURN_WAIT);
    assert(acquire_step(&r, 100, 500, 501, true, false) == RETURN_WAIT);
    assert(acquire_step(&r, 100, 0, 601, false, false) == RETURN_WAIT && !r.since);
    assert(acquire_step(&r, 100, 700, 701, true, false) == RETURN_WAIT);
    assert(acquire_step(&r, 100, 850, 851, false, false) == RETURN_WAIT && !r.since);
    assert(acquire_step(&r, 100, 900, 1151, true, false) == RETURN_WAIT && !r.since);
    assert(acquire_step(&r, 100, 1200, 1201, true, false) == RETURN_WAIT);
    assert(acquire_step(&r, 100, 1700, 1701, true, false) == RETURN_WAIT && r.since == 1700);
    assert(acquire_step(&r, 100, 1950, 1951, true, false) == RETURN_WAIT);
    assert(acquire_step(&r, 100, 2200, 2201, true, false) == RETURN_COMMIT);
    assert(acquire_step(&r, 100, 2300, 2301, true, true) == RETURN_ABORT && !r.since);
    assert(acquire_step(&r, 100, 0, 12100, false, false) == RETURN_ABORT);

    box = 1;
    COMMIT(model, &box);
    assert(confirms == 1 && !requests); /* DJI only */
    selected = true;
    box = 0;
    COMMIT(model, &box);
    assert(cancels == 1 && !requests);
    box = 1;
    put(0x26c, 6);
    put(0x234, 6);
    COMMIT(model, &box);
    assert(errors == 1 && !requests && confirms == 1);
    put(0x234, 2);
    put(0x240, 44);
    reject = true;
    COMMIT(model, &box);
    assert(errors == 2 && !model_refs && !box_refs && requests == 1);
    reject = false;
    for (int i = 0; i < 6; ++i) {
        busy = false;
        box = 1;
        withdrawing = false;
        put(0x234, 2);
        put(0x240, 44);
        COMMIT(model, &box);
        COMMIT(model, &box);
        assert(confirms == 1 && requests == 2+i && model_refs == 1 && box_refs == 1);
        if (i == 0) put(0x240, 45);
        if (i == 1) put(0x234, 1);
        if (i == 2) busy = true;
        if (i == 3) box = 0;
        openipc_finish_return(i != 4);
        assert(!model_refs && !box_refs && confirms == (i == 5 ? 2 : 1));
    }
    assert(errors == 7 && !dismissals && cancels == 1);
    openipc_finish_return(true); /* same DJI model */
    assert(dismissals == 1 && confirms == 2);
    return 0;
}
