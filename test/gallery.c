/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Exercise the actual lifecycle callbacks with no EW runtime or media. */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#define _DARWIN_C_SOURCE
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include "session.h"
static uint64_t now;
static uint64_t mock_ms(void) { return now; }
#define session_ms mock_ms
#include "../preload/playback.c"

static int local, background, other, root;
struct dialog { void *type, *root; int holds, plays, exits, back; };
static bool chosen = true, aircraft;
bool openipc_selected(void) { return chosen; }
bool openipc_aircraft_busy(void) { return aircraft; }
static void lock(void *p) { ++((struct dialog *)p)->holds; }
static void unlock(void *p) { assert(((struct dialog *)p)->holds-- == 1); }
static void *get_root(void *p) { return ((struct dialog *)p)->root; }
static void start(void *p) { ++((struct dialog *)p)->plays; }
static void leave(void *p) { ++((struct dialog *)p)->exits; }
static void back(void *p) { ++((struct dialog *)p)->back; }
static void *tg_sym(const char *name)
{
    if (!strcmp(name, "__vmt_DuGalleryMenuPlayerPage")) return &local;
    if (!strcmp(name, "__vmt_DuGalleryMenuBgVideoPlayerPage")) return &background;
    if (!strcmp(name, "EwLockObject")) return lock;
    if (!strcmp(name, "EwUnlockObject")) return unlock;
    if (!strcmp(name, "CoreView__GetRoot")) return get_root;
    if (!strcmp(name, "DuGalleryMenuPlayerPage_doExit")) return DuGalleryMenuPlayerPage_doExit;
    return NULL;
}
static struct dialog rescue = {.type=&background, .root=&root};
static void find_action(void *owner, void *sender)
{
    struct dialog *menu = owner, *item = sender;
    assert(menu->holds == 1 && item->holds == 1 && item->root == &root);
    ++item->plays;
    DuGalleryMenuPlayerPage_Start(&rescue);
    assert(rescue.plays == item->plays); /* synchronous original Start */
}

static void test_find_action(void)
{
    struct dialog menu = {0}, row = {.root=&root};
    DuMenuItemsEntryActions_GlsPlayBgVideoPageEntryAction(&menu, &row);
    uint64_t ticket = openipc_playback_ticket();
    DuMenuItemsEntryActions_GlsPlayBgVideoPageEntryAction(&menu, &row);
    assert(ticket && !row.plays && menu.holds == 1 && row.holds == 1);
    assert(openipc_playback_update(0) && !rescue.plays);
    row.root = NULL;
    assert(openipc_playback_update(ticket) && !row.plays && !menu.holds && !row.holds);
    now += 300;
    assert(!openipc_playback_update(openipc_playback_ticket()));

    row.root = &root;
    DuMenuItemsEntryActions_GlsPlayBgVideoPageEntryAction(&menu, &row);
    assert(openipc_playback_update(ticket) && !row.plays);
    assert(openipc_playback_update(openipc_playback_ticket()));
    assert(row.plays == 1 && !menu.holds && !row.holds && rescue.holds == 1);
    assert(openipc_playback_update(0) && rescue.plays == 1);
    DuGalleryMenuPlayerPage_exit(&rescue);
    now += 300;
    assert(!openipc_playback_update(openipc_playback_ticket()) && !rescue.holds);
}

static void *tg_sym_next(const char *name, void *current)
{
    if (current == DuMenuItemsEntryActions_GlsPlayBgVideoPageEntryAction) return find_action;
    (void)name;
    if (current == DuGalleryMenuPlayerPage_Start) return start;
    if (current == DuGalleryMenuPlayerPage_exit) return leave;
    if (current == DuGalleryMenuPlayerPage_doExit) return back;
    assert(0);
    return NULL;
}

int main(void)
{
    test_find_action();
    struct dialog album = {.type=&local, .root=&root}, find = {.type=&background}, remote = {.type=&other};
    DuGalleryMenuPlayerPage_Start(&remote);
    chosen = false;
    DuGalleryMenuPlayerPage_Start(&album);
    chosen = true;
    aircraft = true;
    DuGalleryMenuPlayerPage_Start(&album);
    aircraft = false;
    assert(remote.plays == 1 && album.plays == 2 && !openipc_playback_active());
    DuGalleryMenuPlayerPage_Start(&find);
    DuGalleryMenuPlayerPage_Start(&find);
    uint64_t ticket = openipc_playback_ticket();
    assert(ticket && find.holds == 1 && !find.plays);
    assert(openipc_playback_update(ticket) && !find.plays); /* not attached yet */
    find.root = &root;
    assert(openipc_playback_update(0) && !find.plays);
    assert(openipc_playback_update(ticket) && find.plays == 1);
    openipc_playback_preempt();
    assert(find.holds && !find.back); /* Cannot dismiss a playing native page. */
    now += 3600000;
    assert(openipc_playback_update(ticket) && find.plays == 1);
    DuGalleryMenuPlayerPage_exit(&find);
    assert(!find.holds && find.exits == 1 && openipc_playback_active());
    now += 300;
    assert(openipc_playback_update(ticket)); /* stale release */
    assert(!openipc_playback_update(openipc_playback_ticket()));
    DuGalleryMenuPlayerPage_Start(&album);
    ticket = openipc_playback_ticket();
    DuGalleryMenuPlayerPage_doExit(&album);
    now += 500;
    assert(openipc_playback_update(ticket) && album.plays == 2 && album.back == 1 && !album.holds);
    assert(!openipc_playback_update(openipc_playback_ticket()));
    DuGalleryMenuPlayerPage_Start(&album);
    now += 12001;
    assert(openipc_playback_update(0) && album.back == 2 && !album.holds);
    now += 300;
    assert(!openipc_playback_update(openipc_playback_ticket()));
    DuGalleryMenuPlayerPage_Start(&album);
    ticket = openipc_playback_ticket();
    assert(openipc_playback_update(ticket) && album.plays == 3);
    DuGalleryMenuPlayerPage_Start(&find);
    assert(find.plays == 2 && !album.holds && find.holds == 1);
    DuGalleryMenuPlayerPage_exit(&album);
    assert(find.holds && openipc_playback_active());
    find.root = NULL;
    assert(openipc_playback_update(0) && !find.holds);
    openipc_playback_reset();
    DuGalleryMenuPlayerPage_Start(&album);
    ticket = openipc_playback_ticket();
    openipc_playback_preempt();
    assert(!album.holds && album.back == 3 && album.plays == 3);
    now += 300;
    assert(openipc_playback_update(ticket) && album.plays == 3);
    assert(!openipc_playback_update(openipc_playback_ticket()));
    assert(!openipc_playback_active() && !openipc_playback_ticket());
    return 0;
}
