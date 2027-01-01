/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* A separate selector in the N3's native Transmission menu. The source,
 * index and labels are local to this module. No DJI VT setter is used. */
#define _GNU_SOURCE
#include <string.h>
#include "tg_sym.h"
#include "aircraft.h"
#include "channel.h"

#define API __attribute__((visibility("default")))
struct ref { void *object, *read, *write; };
enum control { FREQUENCY, WIDTH, CONTROL_COUNT };
static void *source[CONTROL_COUNT];
static struct ref outlet[CONTROL_COUNT];

static void *field(void *object, size_t offset)
{
    void *value = NULL;
    if (object) memcpy(&value, (char *)object + offset, sizeof value);
    return value;
}

static int current(void *self)
{
    if (self == source[WIDTH]) return openipc_selected_width() == 40;
    int index = self == source[FREQUENCY] ? tune_index(openipc_selected_channel()) : -1;
    return index < 0 ? tune_index(TUNE_DEFAULT) : index;
}

static void select_channel(void *self, int index)
{
    if (!self) return;
    struct openipc_input target = {openipc_selected_channel(), openipc_selected_width()};
    if (self == source[FREQUENCY]) target.channel = tune_channel(index);
    else if (self == source[WIDTH] && (index == 0 || index == 1)) target.width = index ? 40 : 20;
    else return;
    openipc_tune_prompt(target, PROMPT_TRANSMISSION);
}

void openipc_tune_changed(void)
{
    void (*notify)(struct ref, int) = tg_sym("EwNotifyRefObservers");
    if (!notify) return;
    for (unsigned i = 0; i < CONTROL_COUNT; ++i)
        if (source[i]) notify(outlet[i], 0);
}

/* Bound only to this one EW source. Delegate other data sources, even
 * when a DJI value is being enumerated in the same menu. */
API int MxBindableMenuItemSelectorDataSource_Size(void *self)
{
    if (self && self == source[FREQUENCY]) return TUNE_COUNT;
    if (self && self == source[WIDTH]) return 2;
    int (*next)(void *) = tg_sym_next("MxBindableMenuItemSelectorDataSource_Size",
                                      MxBindableMenuItemSelectorDataSource_Size);
    return next ? next(self) : 0;
}

API void *MxBindableMenuItemSelectorDataSource_DisplayNameForIndex(void *self, int index)
{
    if (self && self == source[WIDTH]) {
        void *(*str)(const char *) = tg_sym("EwNewStringAnsi");
        return str && (index == 0 || index == 1) ? str(index ? "40 MHz" : "20 MHz") : NULL;
    }
    if (self && self == source[FREQUENCY]) {
        unsigned ch = tune_channel(index);
        void *(*str)(const char *) = tg_sym("EwNewStringAnsi");
        char name[32];
        if (!str || !tune_label(ch, name, sizeof name)) return NULL;
        return str(name);
    }
    void *(*next)(void *, int) = tg_sym_next("MxBindableMenuItemSelectorDataSource_DisplayNameForIndex",
                                             MxBindableMenuItemSelectorDataSource_DisplayNameForIndex);
    return next ? next(self, index) : NULL;
}

/* Tinkerglass core.menu also uses AddItemFromData. Allocate native
 * selector data and value objects, without copying a DJI device outlet. */
static void *selector(enum control which)
{
    void *(*make)(void *, uintptr_t) = tg_sym("EwNewObjectIndirect");
    void *(*str)(const char *, int) = tg_sym("EwNewStringUtf8");
    void *(*share)(void *) = tg_sym("EwShareString");
    void *row_type = tg_sym("__vmt_MxBindableMenuItemData");
    void *value_type = tg_sym("__vmt_MxBindableMenuItemSelectorValue");
    if (!make || !str || !share || !row_type || !value_type) return NULL;
    if (!source[which]) {
        void *type = tg_sym("__vmt_MxBindableMenuItemSelectorDataSource");
        void (*hold)(void *) = tg_sym("EwLockObject");
        struct ref (*bind)(void *, void *, void *) = tg_sym("EwNewRef");
        if (!type || !hold || !bind ||
            field(type, 0x58) != MxBindableMenuItemSelectorDataSource_Size ||
            field(type, 0x60) != MxBindableMenuItemSelectorDataSource_DisplayNameForIndex)
            return NULL;
        void *model = make(type, 0);
        if (!model || field(model, 0) != type) return NULL;
        /* A single empty selector model is shared by the lifetime of
         * this UI process. Do not retain any page or its controls. */
        hold(model);
        source[which] = model;
        outlet[which] = bind(model, current, select_channel);
    }
    char *row = make(row_type, 0), *value = make(value_type, 0);
    if (!row || !value || field(row, 0) != row_type || field(value, 0) != value_type ||
        field(row, 0x20) || field(value, 0x20) || field(value, 0x28)) return NULL;
    const char *label = which == WIDTH ? "OpenIPC 带宽" : "OpenIPC 频率";
    const char *key = which == WIDTH ? "openipc-width" : "openipc-channel";
    void *caption = str(label, (int)strlen(label)), *id = str(key, (int)strlen(key));
    if (!caption || !id || !(id = share(id))) return NULL;
    int32_t kind = 3; /* DuThemedControlsSubMenuSelectorMenuItem */
    memcpy(value + 0x20, &source[which], sizeof source[which]);
    memcpy(value + 0x28, &outlet[which], sizeof outlet[which]);
    memcpy(row + 0x20, &value, sizeof value);
    memcpy(row + 0x80, &caption, sizeof caption);
    memcpy(row + 0x88, &id, sizeof id);
    memcpy(row + 0x90, &kind, sizeof kind);
    return row;
}

static void add_channel(void *self)
{
    if (!self || !openipc_selected() || field(self, 0) != tg_sym("__vmt_DuTransmissionMenuMenu") ||
        !openipc_tune_session()) return;
    void (*add)(void *, void *) = tg_sym("MxBindableAbstractMenu_AddItemFromData");
    void *(*at)(void *, int) = tg_sym("CoreOutline_GetViewAtIndex");
    int (*count)(void *) = tg_sym("CoreOutline_CountViews");
    void *type = tg_sym("__vmt_DuThemedControlsSubMenuSelectorMenuItem");
    void *provider = tg_sym("__vmt_DuThemedControlsMenuItemProvider");
    if (!add || !at || !count || !type || !provider || field(field(self, 0x250), 0) != provider)
        return;
    void *outline = (char *)self + 0xad0;
    int n = count(outline);
    if (n < 0 || n > 64 - CONTROL_COUNT) return;
    bool exists[CONTROL_COUNT] = {false};
    for (int row = 0; row < n; ++row) {
        void *widget = at(outline, row);
        if (field(widget, 0) != type) continue;
        for (unsigned i = 0; i < CONTROL_COUNT; ++i)
            if (source[i] && field(widget, 0x978) == source[i]) exists[i] = true;
    }
    for (unsigned i = 0; i < CONTROL_COUNT; ++i) {
        if (exists[i]) continue;
        void *row = selector((enum control)i);
        if (row) add(self, row);
    }
}

API void MxBindableMenu_Postreload(void *self)
{
    void (*next)(void *) = tg_sym_next("MxBindableMenu_Postreload", MxBindableMenu_Postreload);
    if (!next) return;
    add_channel(self);
    next(self);
}
