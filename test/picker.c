/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* A third-party picker can own a row on either side of OpenIPC. It may
 * consume presses directly, including the press that returns to stock. */
#include <assert.h>
#include "../preload/picker.c"

static unsigned char model[0x280], row[0x98], value[0x60];
static int group_type, tiles_type, model_type, key, another;
static void *tiles = &tiles_type;
static int ours, active, presses, delivered, starts, stops, errors, refs;
static bool enabled, selected, switching, acquiring, busy, stale, deny;

bool openipc_picker_enabled(void) { return enabled; }
int openipc_picker_row(void *source) { return source == &tiles ? ours : -1; }
bool openipc_selected(void) { return selected; }
bool openipc_returning(void) { return switching; }
bool openipc_acquiring(void) { return acquiring; }
bool openipc_aircraft_busy(void) { return busy; }
bool openipc_request_return(void) { ++stops; return switching = !deny; }
void openipc_return_failed(void) { ++errors; }
void DuStatusMenuUavSwitchDataSource_OnSetToSetUavType(void *object, int i)
{
    assert(object == model && i == ours);
    ++starts;
}

static void put(int at, int n) { memcpy(model + at, &n, sizeof n); }
static int current(void *self) { assert(self == model); return active; }
static void provider(void *self, int i) { assert(self == model); ++presses; delivered = i; }
static void hold(void *obj) { assert(obj == model || obj == &tiles); ++refs; }
static void drop(void *obj) { assert(obj == model || obj == &tiles); assert(--refs >= 0); }
static void *lookup(void *k, void *type)
{
    assert(k == &key && type == &model_type);
    return stale ? (void *)&another : (void *)model;
}
static void *at(void *self, int i) { (void)self; return i ? NULL : row; }
static void *tg_sym_next(const char *name, void *fn)
{
    assert(!strcmp(name,"DuStatusMenuUavSwitchSpecialMenuDataSource_At") && fn == GROUP);
    return at;
}
static void *tg_sym(const char *name)
{
    if (!strcmp(name, "EwGetAutoObject")) return lookup;
    if (!strcmp(name, "DuStatusMenugUavSwitchDataSource")) return &key;
    if (!strcmp(name, "__vmt_DuStatusMenuUavSwitchDataSource")) return &model_type;
    if (!strcmp(name, "__vmt_MxBindableMenuItemRadioGroupValue")) return &group_type;
    if (!strcmp(name, "__vmt_DuStatusMenuUavSwitchItemMenuDataSource")) return &tiles_type;
    if (!strcmp(name, "EwLockObject")) return hold;
    if (!strcmp(name, "EwUnlockObject")) return drop;
    assert(0);
    return NULL;
}

static set_fn bind_group(int kind)
{
    void *v = value, *type = &group_type;
    memcpy(row+0x20, &v, sizeof v);
    memcpy(row+0x90, &kind, sizeof kind);
    memcpy(value, &type, sizeof type);
    struct binding b = {&tiles, model, current, provider};
    memcpy(value+0x20, &b, sizeof b);
    assert(GROUP(NULL, 0) == row && !GROUP(NULL, 1));
    memcpy(&b, value+0x20, sizeof b);
    assert(b.model == model && b.get == current && b.source == &tiles);
    return b.set;
}

int main(void)
{
    assert(openipc_origin() == INPUT_STOCK);
    assert(bind_group(0x16) == provider);
    enabled = true;
    assert(bind_group(0x17) == provider);
    put(0x230, 2); put(0x26c, 5); put(0x240, 72);
    set_fn pick = bind_group(0x16);
    assert(pick != provider && !refs);
    pick(model, 3);
    assert(presses == 1 && delivered == 3);
    for (int i = 0; i < 2; ++i) {
        int other = 6 - i;
        ours = 5 + i;
        active = other;
        presses = 0;
        pick(model, ours);
        assert(!presses && starts == i + 1 && openipc_origin() == INPUT_OTHER);
        assert(openipc_yield_previous() && presses == 1 && delivered == 2 && refs == 2);
        assert(openipc_reselecting(model, 2) && !openipc_reselecting(model, 1));
        assert(!openipc_previous_idle());
        acquiring = true;
        pick(model, other);
        assert(presses == 1);
        active = 2;
        assert(openipc_previous_idle());
        openipc_end_acquire();
        acquiring = false;
        assert(openipc_origin() == INPUT_STOCK && !refs);
        selected = true;
        presses = 0;
        pick(model, other);
        pick(model, other);
        assert(!presses && refs == 2 && stops == i + 1);
        selected = switching = false;
        assert(openipc_forward_choice(true) && !refs && delivered == other && presses == 1);
        assert(!openipc_forward_choice(true) && !errors);
    }
    for (int i = 0; i < 7; ++i) {
        selected = true;
        presses = 0;
        deny = i == 4;
        pick(model, 5);
        stale = i == 0;
        busy = i == 1;
        if (i == 2) put(0x240, 73);
        if (i == 5) assert(bind_group(0x16) == pick);
        if (i == 6) ++ours;
        selected = switching = false;
        assert(openipc_forward_choice(i != 3) == !deny);
        assert(!presses && !refs && errors == i+1);
        put(0x240, 72);
        busy = stale = false;
    }
    /* A direct stock switch skips the normal commit callback too. */
    deny = false;
    model[0x271] = 1;
    for (int i = 0; i < 2; ++i) {
        selected = true;
        presses = 0;
        pick(model, 3);
        assert(switching && refs == 2 && !presses);
        if (i) put(0x244, 97);
        selected = switching = false;
        assert(openipc_forward_choice(true) && !refs);
        assert(presses == !i && delivered == 3);
    }
    return 0;
}
