/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* On this build, the stock commit slot sends its product request
 * synchronously. Keep the user's actual choice alive on the UI thread
 * until the receiver has finished returning the hardware to DJI. */
#include <string.h>
#include "aircraft.h"
#include "tg_sym.h"

typedef void (*commit_fn)(void *, void *);
typedef void (*object_fn)(void *);
struct target { int row, product; };
static struct deferred {
    void *model, *box;
    commit_fn commit;
    object_fn drop;
    struct target target;
} pending;

static int value(void *object, size_t offset)
{
    int result;
    memcpy(&result, (char *)object + offset, sizeof result);
    return result;
}

/* ZV300 01.00.0900 UavSwitchDataSource. The original slot reads
 * pendingRow, count and products[row]. Never pass the extra row to it. */
static bool target(void *model, struct target *t)
{
    if (!model) return false;
    int row = value(model, 0x234), count = value(model, 0x26c);
    if (row < 0 || row >= count || count > OPENIPC_TABLE_MAX) return false;
    *t = (struct target){row, value(model, 0x238 + 4u * row)};
    return true;
}

static int button(void *box)
{
    int (*get)(void *) = tg_sym("MxMessageBoxMessageBox_OnGetSelectedButtonIndex");
    return box && get ? get(box) : -1;
}

#define COMMIT DuStatusMenuUavSwitchDataSource_onCommit
__attribute__((visibility("default"))) void COMMIT(void *model, void *box)
{
    commit_fn original = tg_sym_next("DuStatusMenuUavSwitchDataSource_onCommit", COMMIT);
    if (!openipc_selected()) {
        if (original) original(model, box);
        return;
    }
    if (openipc_returning() || pending.model) return;
    int choice = button(box);
    if (choice == 0) {
        if (original) original(model, box);
        return;
    }
    if (choice != 1) return;
    struct target t;
    object_fn hold = tg_sym("EwLockObject"), drop = tg_sym("EwUnlockObject");
    if (!original || !hold || !drop || !target(model, &t) || openipc_aircraft_busy()) {
        openipc_return_failed();
        return;
    }
    hold(model);
    hold(box);
    pending = (struct deferred){model, box, original, drop, t};
    if (!openipc_request_return()) openipc_finish_return(false);
}

void openipc_finish_return(bool ready)
{
    struct deferred d = pending;
    pending = (struct deferred){0};
    if (!d.model) {
        if (openipc_forward_choice(ready)) return;
        /* The original DJI aircraft was already selected in the DJI
         * model. No product change or new pairing action is required. */
        if (ready) openipc_dismiss_menu();
        else openipc_return_failed();
        return;
    }
    struct target t;
    bool valid = ready && !openipc_aircraft_busy() && button(d.box) == 1 &&
                 target(d.model, &t) && t.row == d.target.row && t.product == d.target.product;
    if (valid) d.commit(d.model, d.box);
    d.drop(d.box);
    d.drop(d.model);
    if (!valid) openipc_return_failed();
}
