/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* On N3 01.00.0900 the Safety action creates a player page and starts
 * it in a single EW call. Wait for VIDEO0 before that call. Album pages
 * can also start independently, so retain their existing Start gate. */
#define _GNU_SOURCE
#include <stdatomic.h>
#include <string.h>
#include "tg_sym.h"
#include "aircraft.h"
#include "session.h"
#include "playback.h"

#define API __attribute__((visibility("default")))
typedef void (*page_fn)(void *);
typedef void (*action_fn)(void *, void *);
static struct playback_gate gate;
static _Atomic uint64_t requested;
static struct {
    void *object, *root;
    void *(*get_root)(void *);
    page_fn start, release, back;
    action_fn action;
    void *owner;
} page;

static void move(enum playback_phase phase)
{
    playback_move(&gate, phase, session_ms());
    atomic_store(&requested, phase == PB_LIVE ? 0 : gate.ticket);
}

uint64_t openipc_playback_ticket(void) { return atomic_load(&requested); }
bool openipc_playback_active(void) { return playback_phase(gate) != PB_LIVE; }

static void drop_page(void)
{
    if (page.owner) page.release(page.owner);
    if (page.object) page.release(page.object);
    memset(&page, 0, sizeof page);
}

void openipc_playback_reset(void)
{
    move(PB_LIVE);
    drop_page();
}

static void returning(void)
{
    move(PB_RETURN);
    drop_page();
}

static bool local_page(void *self)
{
    void *type = NULL;
    if (self) memcpy(&type, self, sizeof type);
    return type && (type == tg_sym("__vmt_DuGalleryMenuPlayerPage") ||
                    type == tg_sym("__vmt_DuGalleryMenuBgVideoPlayerPage"));
}

/* A stock menu tap passes the actual item as the EW sender. Retain it
 * while draining the viewer. A detached menu cancels the request. */
API void DuMenuItemsEntryActions_GlsPlayBgVideoPageEntryAction(void *self, void *sender)
{
    action_fn next = tg_sym_next("DuMenuItemsEntryActions_GlsPlayBgVideoPageEntryAction",
                                 DuMenuItemsEntryActions_GlsPlayBgVideoPageEntryAction);
    if (!next) return;
    if (!openipc_selected() || openipc_aircraft_busy()) {
        next(self, sender);
        return;
    }
    if (!self || !sender || openipc_playback_active()) return;
    page_fn hold = tg_sym("EwLockObject"), release = tg_sym("EwUnlockObject");
    void *(*root)(void *) = tg_sym("CoreView__GetRoot");
    void *attached = root ? root(sender) : NULL;
    if (!hold || !release || !attached) return;
    hold(self);
    hold(sender);
    page.owner = self;
    page.object = sender;
    page.action = next;
    page.root = attached;
    page.release = release;
    page.get_root = root;
    move(PB_OPENING);
}

static void enter_find(void)
{
    action_fn action = page.action;
    void *owner = page.owner, *sender = page.object;
    page_fn release = page.release;
    memset(&page, 0, sizeof page);
    /* The new page uses this already-released display. If the
     * original action declines the request, go through normal return. */
    move(PB_REPLAY);
    action(owner, sender);
    release(owner);
    release(sender);
    if (!page.object) returning();
}

API void DuGalleryMenuPlayerPage_Start(void *self)
{
    page_fn start = tg_sym_next("DuGalleryMenuPlayerPage_Start", DuGalleryMenuPlayerPage_Start);
    if (!start) return;
    if (!openipc_selected() || !local_page(self) || openipc_aircraft_busy()) {
        start(self);
        return;
    }
    if (page.object == self && playback_phase(gate) == PB_OPENING) return;
    bool native_owns = playback_phase(gate) == PB_REPLAY;
    page_fn hold = tg_sym("EwLockObject"), release = tg_sym("EwUnlockObject");
    void *(*root)(void *) = tg_sym("CoreView__GetRoot");
    page_fn back = tg_sym("DuGalleryMenuPlayerPage_doExit");
    if (!hold || !release || !root || !back) {
        if (back) back(self);
        return;
    }
    hold(self);
    drop_page();
    page.object = self;
    page.root = root(self);
    page.get_root = root;
    page.release = release;
    page.start = start;
    page.back = back;
    move(native_owns ? PB_REPLAY : PB_OPENING);
    if (native_owns) start(self);
}

/* Back can arrive before the stock player has entered its first state.
 * Withdraw the queued request before any late acknowledgement can play. */
API void DuGalleryMenuPlayerPage_doExit(void *self)
{
    page_fn back = tg_sym_next("DuGalleryMenuPlayerPage_doExit", DuGalleryMenuPlayerPage_doExit);
    if (page.object == self && playback_phase(gate) == PB_OPENING) move(PB_RETURN);
    if (back) back(self);
    if (page.object == self && playback_phase(gate) == PB_RETURN) drop_page();
}

API void DuGalleryMenuPlayerPage_exit(void *self)
{
    page_fn exit_page = tg_sym_next("DuGalleryMenuPlayerPage_exit", DuGalleryMenuPlayerPage_exit);
    if (exit_page) exit_page(self);
    if (self && page.object == self) returning();
}

/* A real DJI link may become active while the request waits for VIDEO0.
 * Cancel only our own deferred Start. An active player belongs to DJI. */
void openipc_playback_preempt(void)
{
    if (playback_phase(gate) != PB_OPENING) return;
    void *root = page.get_root(page.object);
    if (page.back && root && (!page.root || root == page.root)) page.back(page.object);
    if (page.object) returning();
}

bool openipc_playback_update(uint64_t released)
{
    if (!openipc_playback_active()) return false;
    void *root = page.object ? page.get_root(page.object) : NULL;
    if (!page.root && root) page.root = root;
    /* A dialog can be inserted asynchronously. Do not start playback
     * before attachment, or after the wearer has already backed out. */
    if (playback_phase(gate) != PB_RETURN && (!root || root != page.root)) released = 0;
    bool attached = !page.root || root == page.root;
    switch (playback_step(gate, released, attached, session_ms())) {
    case PB_ENTER:
        if (page.action) {
            enter_find();
            break;
        }
        move(PB_REPLAY);
        page.start(page.object);
        break;
    case PB_BACK:
        if (page.back && attached && root) page.back(page.object);
        if (page.object) returning();
        break;
    case PB_RESUME:
        openipc_playback_reset();
        return false;
    case PB_WAIT:
        break;
    }
    return true;
}
