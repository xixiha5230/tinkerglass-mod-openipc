/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Only the stock Select Aircraft radio group owns this binding. A provider
 * may consume a press before the stock setter, or commit it without ever
 * calling that setter. Coordinate the press at the group's own outlet. */
#include <stddef.h>
#include <string.h>
#include "aircraft.h"
#include "tg_sym.h"

typedef int (*get_fn)(void *);
typedef void (*set_fn)(void *, int);
typedef void (*ref_fn)(void *);
struct binding {
    void *source, *model;
    get_fn get;
    set_fn set;
};
_Static_assert(sizeof(struct binding) == 32, "N3 radio group");
static struct binding picker;
static unsigned revision;
static struct transfer {
    struct binding binding;
    ref_fn drop;
    unsigned revision;
    int row, ours, count, current, product, target;
} incoming, outgoing;

extern void DuStatusMenuUavSwitchDataSource_OnSetToSetUavType(void *, int);

static void *field(const void *object, size_t offset)
{
    void *v = NULL;
    if (object) memcpy(&v, (const char *)object + offset, sizeof v);
    return v;
}

static int number(const void *object, size_t offset)
{
    int n;
    memcpy(&n, (const char *)object + offset, sizeof n);
    return n;
}

static int stock_count(void *model)
{
    int n = number(model, 0x26c);
    return n > 0 && n <= OPENIPC_TABLE_MAX ? n : 0;
}

/* The two supported N3 builds use the same 13-entry stock table. Only
 * the current stock row or a row inside this table has a DJI product. */
static int product(void *model, int row)
{
    return number(model, 0x238 + 4u * row);
}

static bool direct(void *model)
{
    return ((const unsigned char *)model)[0x271] != 0;
}

/* Only dereference a live model supplied by EW. No retained menu widgets. */
static bool current_model(void *model)
{
    void *(*get)(void *, void *) = tg_sym("EwGetAutoObject");
    void *key = tg_sym("DuStatusMenugUavSwitchDataSource");
    void *type = tg_sym("__vmt_DuStatusMenuUavSwitchDataSource");
    return model && get && key && type && get(key, type) == model;
}

static bool retain(struct transfer *t, int row)
{
    ref_fn hold = tg_sym("EwLockObject"), drop = tg_sym("EwUnlockObject");
    if (!hold || !drop || t->drop || !current_model(picker.model)) return false;
    int current = number(picker.model, 0x230), count = stock_count(picker.model);
    int ours = openipc_picker_row(picker.source);
    if (current < 0 || current >= count || row < 0 || ours < count || row == ours) return false;
    hold(picker.model);
    hold(picker.source);
    *t = (struct transfer){
        .binding = picker, .drop = drop, .revision = revision, .row = row, .ours = ours,
        .count = count, .current = current, .product = product(picker.model, current),
        .target = row < count ? product(picker.model, row) : 0
    };
    return true;
}

static bool same_aircraft(const struct transfer *t)
{
    void *m = t->binding.model;
    return t->drop && current_model(m) && t->count == stock_count(m) &&
           number(m, 0x230) == t->current && product(m, t->current) == t->product;
}

static void release(struct transfer *t)
{
    if (!t->drop) return;
    t->drop(t->binding.source);
    t->drop(t->binding.model);
    *t = (struct transfer){0};
}

enum input_origin openipc_origin(void)
{
    if (!picker.model) return INPUT_STOCK;
    if (!current_model(picker.model)) return INPUT_INVALID;
    int n = stock_count(picker.model);
    int row = picker.get(picker.model);
    if (!n || row < -1) return INPUT_INVALID;
    if (row < n) return INPUT_STOCK;
    return row == openipc_picker_row(picker.source) ? INPUT_INVALID : INPUT_OTHER;
}

/* A non-DJI provider owns its exit. Ask its actual picker callback to
 * reselect the already paired aircraft. Never manufacture a product id. */
bool openipc_yield_previous(void)
{
    if (openipc_origin() != INPUT_OTHER || !retain(&incoming, picker.get(picker.model)))
        return false;
    incoming.binding.set(incoming.binding.model, incoming.current);
    return true;
}

bool openipc_reselecting(void *model, int row)
{
    return incoming.drop && incoming.binding.model == model && row == incoming.current;
}

bool openipc_previous_idle(void)
{
    return same_aircraft(&incoming) &&
           incoming.binding.get(incoming.binding.model) == incoming.current;
}

void openipc_end_acquire(void)
{
    release(&incoming);
}

bool openipc_forward_choice(bool ready)
{
    if (!outgoing.drop) return false;
    struct transfer t = outgoing;
    outgoing = (struct transfer){0};
    bool ok = ready && same_aircraft(&t) && !openipc_aircraft_busy() &&
              t.revision == revision && t.ours == openipc_picker_row(picker.source) &&
              (t.row >= t.count || (direct(picker.model) && product(picker.model, t.row) == t.target));
    if (ok) t.binding.set(t.binding.model, t.row);
    release(&t);
    if (!ok) openipc_return_failed();
    return true;
}

static void select_input(void *model, int index)
{
    if (model != picker.model || !picker.set || openipc_acquiring() || openipc_returning()) return;
    int ours = openipc_picker_row(picker.source);
    if (ours >= 0 && index == ours) {
        if (!openipc_selected()) DuStatusMenuUavSwitchDataSource_OnSetToSetUavType(model, index);
        return;
    }
    /* An extra row or a direct stock switch has no stock confirmation
     * slot. Delay the press itself. Keep the original confirmation path
     * for other DJI aircraft, including cancellation without interruption. */
    if (openipc_selected() && index >= 0 && (index >= stock_count(model) ||
        (direct(model) && index != number(model, 0x230)))) {
        if (ours < 0 || openipc_aircraft_busy() || !retain(&outgoing, index)) {
            openipc_return_failed();
        } else if (!openipc_request_return()) {
            openipc_forward_choice(false);
        }
        return;
    }
    picker.set(model, index);
}

/* Only replace the setter on the newly populated item. The observer
 * identity (model + getter), firmware tables and other groups stay intact. */
#define GROUP DuStatusMenuUavSwitchSpecialMenuDataSource_At
__attribute__((visibility("default"))) void *GROUP(void *source, int index)
{
    void *(*next)(void *, int) = tg_sym_next("DuStatusMenuUavSwitchSpecialMenuDataSource_At", GROUP);
    void *row = next ? next(source, index) : NULL;
    if (!row || !openipc_picker_enabled() || number(row, 0x90) != 0x16) return row;
    void *value = field(row, 0x20);
    if (!value || field(value, 0) != tg_sym("__vmt_MxBindableMenuItemRadioGroupValue")) return row;
    struct binding ref;
    memcpy(&ref, (char *)value + 0x20, sizeof ref);
    if (!ref.source || !ref.model || !ref.get || !ref.set || ref.set == select_input ||
        field(ref.source, 0) != tg_sym("__vmt_DuStatusMenuUavSwitchItemMenuDataSource") ||
        !current_model(ref.model)) return row;
    picker = ref;
    ++revision;
    ref.set = select_input;
    memcpy((char *)value + 0x20 + offsetof(struct binding, set), &ref.set, sizeof ref.set);
    return row;
}
