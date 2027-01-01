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
