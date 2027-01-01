/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* UI thread only. Adapted from Tinkerglass mods/analog/stock_ui.c.
 * The idle manager owns a screensaver independent of the home picture.
 * Never register a DJI busy source: an unknown one can start DJI liveview.
 * Only retire a state that this session entered and nobody else needs. */
#define _GNU_SOURCE
#include <stdbool.h>
#include "tg_sym.h"

void openipc_awake(bool live)
{
    enum { ACTIVE = 0, SCREENSAVER = 1, BUSY = 3, AWAY = 4 };
    static bool held;
    if (!held && !live) return;
    void *(*get)(const void *, const void *) = tg_sym("EwGetAutoObject");
    void *key = tg_sym("DuPowerManagementgIdleManager");
    void *type = tg_sym("__vmt_DuPowerManagementIdleManager");
    int (*state)(void *) = tg_sym("MxPowerManagementIdleManager_OnGetState");
    int (*busy)(void *) = tg_sym("MxPowerManagementIdleManager_Busy");
    void (*enter)(void *) = tg_sym("MxPowerManagementIdleManager_onBecomeBusy");
    void (*leave)(void *) = tg_sym("MxPowerManagementIdleManager_onLeaveBusy");
    if (!get || !key || !type || !state || !busy || !enter || !leave) return;
    void *idle = get(key, type);
    if (!idle) return;
    int current = state(idle);
    if (live && (current == ACTIVE || current == SCREENSAVER || current == AWAY)) {
        enter(idle);
        held = state(idle) == BUSY;
    } else if (!live) {
        if (held && current == BUSY && !(busy(idle) & 255)) leave(idle);
        held = false;
    }
}
