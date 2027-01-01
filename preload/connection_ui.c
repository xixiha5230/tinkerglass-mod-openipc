/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* N3 01.00.0900. Use the stock progress group and status menu title.
 * Leave every original notification and its action in the stock UI. */
#define _GNU_SOURCE
#include <stdint.h>
#include <string.h>
#include "tg_sym.h"
#include "aircraft.h"
#include "video_model.h"

#define API __attribute__((visibility("default")))
struct slot { void *owner, *callback; };
static enum openipc_page page;
static void *progress, *parent;

static void *menu_owner(void)
{
    void *(*get)(void *, void *) = tg_sym("EwGetAutoObject");
    void *menu = tg_sym("MxBindablegMenuController");
    void *type = tg_sym("__vmt_MxBindableMenuController");
    void *controller = get && menu && type ? get(menu, type) : NULL;
    void *owner = NULL;
    if (controller) memcpy(&owner, (char *)controller + 32, sizeof owner);
    return owner;
}

/* This component already owns the spinner, its 100 ms timer and localized
 * switching text. Use a separate instance so we only dismiss our own UI. */
static void spinner(bool start)
{
    void (*hold)(void *) = tg_sym("EwLockObject");
    void (*drop)(void *) = tg_sym("EwUnlockObject");
    void (*present)(void *, void *, void *, void *, void *, void *, void *, void *,
                    struct slot, struct slot, int) = tg_sym("CoreGroup__PresentDialog");
    void (*dismiss)(void *, void *, void *, void *, void *, struct slot, struct slot, int) =
        tg_sym("CoreGroup__DismissDialog");
    int (*index)(void *, void *) = tg_sym("CoreGroup_GetIndexOfDialog");
    struct slot none = {0};
    if (!hold || !drop || !present || !dismiss || !index) return;
    if (start && !progress) {
        void *owner = menu_owner(), *type = tg_sym("__vmt_DuStatusMenuUavSwitchOnGoing");
        void *(*make)(void *, uintptr_t) = tg_sym("EwNewObjectIndirect");
        void *box = owner && type && make ? make(type, 0) : NULL;
        if (!box) return;
        hold(owner);
        hold(box);
        parent = owner;
        progress = box;
        present(owner, box, NULL, NULL, NULL, NULL, NULL, NULL, none, none, 0);
    } else if (!start && progress) {
        if (index(parent, progress) >= 0)
            dismiss(parent, progress, NULL, NULL, NULL, none, none, 0);
        drop(progress);
        drop(parent);
        parent = progress = NULL;
    }
}

/* Resolve the application's real background layer once on selection. */
static void *child(void *group, const char *name)
{
    int (*count)(void *) = tg_sym("CoreGroup_CountViews");
    void *(*at)(void *, int) = tg_sym("CoreGroup_GetViewAtIndex");
    void *type = tg_sym(name);
    if (!group || !type || !count || !at) return NULL;
    for (int i = 0, n = count(group); i < n; ++i) {
        void *view = at(group, i), *vmt = NULL;
        if (view) memcpy(&vmt, view, sizeof vmt);
        if (vmt == type) return view;
    }
    return NULL;
}

void *openipc_background(void)
{
    void *(*root)(void *) = tg_sym("CoreView__GetRoot");
    void *owner = menu_owner();
    void *app = root && owner ? root(owner) : NULL;
    return child(app ? app : owner, "__vmt_DuBackgroundBackgroundLayer");
}

/* N3 has two paths named "switch aircraft". The system-wide switch
 * proposal also presents a blocking HintWindow. Waiting for a signal
 * must stay non-modal, so use only the stock capsule queue and formatter.
 * No device event, flight log, alert filter or new window is needed. */
static struct {
    void *queue, *item;
    void (*remove)(void *, void *);
    void (*drop)(void *);
} hint;

/* Only format our private replacement object during this synchronous EW
 * call. DJI labels (even for another instance of this class) pass through. */
static void *formatting;
#define SOURCE_NAME DuNotificationContentsUserProposeUAVReplacement_StrToReplace
API void *SOURCE_NAME(void *self, int form, int index, int extra)
{
    if (self && self == formatting && form == 2 && index == 0) {
        void *(*str)(const char *) = tg_sym("EwNewStringAnsi");
        return str ? str("OpenIPC") : NULL;
    }
    void *(*next)(void *, int, int, int) = tg_sym_next(
        "DuNotificationContentsUserProposeUAVReplacement_StrToReplace", SOURCE_NAME);
    return next ? next(self, form, index, extra) : NULL;
}

static void *connecting_text(void *(*make)(void *, uintptr_t))
{
    void *vmt = tg_sym("__vmt_DuNotificationContentsUserProposeUAVReplacement");
    void *resource = tg_sym("DuStringsfpv_capsule_switch_aircraft_connecting_list");
    void *type = tg_sym("__vmt_DuNotificationContentsNotificationContent");
    void *(*localize)(void *) = tg_sym("EwGetVariantOfString");
    void *(*share)(void *) = tg_sym("EwShareString");
    void *(*format)(void *, void *, int, void *, int) =
        tg_sym("DuNotificationContentsNotificationContent_replacePlaceHoldersForForm");
    if (!vmt || !type || !localize || !share || !format || !resource || formatting) return NULL;
    void *resolve;
    memcpy(&resolve, (char *)vmt + 0x58, sizeof resolve);
    if (resolve != SOURCE_NAME) return NULL;
    void *text = localize(resource);
    void *content = make(type, 0);
    void *replacement = make(vmt, 0);
    if (!content || !text || !replacement) return NULL;
    formatting = replacement;
    void *name = format(content, replacement, 2, text, 0);
    formatting = NULL;
    return name ? share(name) : NULL;
}

static void connection_hint(bool waiting)
{
    if (!waiting && hint.item) {
        hint.remove(hint.queue, hint.item);
        hint.drop(hint.item);
        hint.drop(hint.queue);
        memset(&hint, 0, sizeof hint);
    }
    if (!waiting || hint.item || !openipc_selected() || openipc_aircraft_busy()) return;
    void *(*get)(void *, void *) = tg_sym("EwGetAutoObject");
    void *(*make)(void *, uintptr_t) = tg_sym("EwNewObjectIndirect");
    void *key = tg_sym("MxNotificationgCapsuleNotifications");
    void *type = tg_sym("__vmt_MxNotificationCapsuleNotifications");
    void *note = tg_sym("__vmt_MxNotificationNotification");
    void (*hold)(void *) = tg_sym("EwLockObject");
    void (*drop)(void *) = tg_sym("EwUnlockObject");
    void (*add)(void *, void *) = tg_sym("MxNotificationCapsuleNotifications_Add");
    void (*remove)(void *, void *) = tg_sym("MxNotificationCapsuleNotifications_Remove");
    void (*level)(void *, int) = tg_sym("MxNotificationNotification_OnSetLevel");
    if (!get || !make || !key || !type || !note || !hold || !drop || !add || !remove || !level) return;
    void *queue = get(key, type);
    void *item = make(note, 0);
    if (!queue || !item) return;
    void *caption = connecting_text(make);
    if (!caption) return;
    /* Initialize only the new local notification. The capsule comparator
     * uses value equality, so keep a module-specific key separate from
     * every DJI sensor code. Level 1 yields to cautions and warnings. */
    const uint32_t id = 0x4f495043; /* OIPC */
    memcpy((char *)item + 0x48, &caption, sizeof caption);
    memcpy((char *)item + 0x80, &id, sizeof id);
    level(item, 1);
    hold(queue);
    hold(item);
    hint.queue = queue;
    hint.item = item;
    hint.drop = drop;
    hint.remove = remove;
    add(queue, item);
}

bool openipc_live(void)
{
    return page == PAGE_VIDEO;
}

void openipc_page(enum openipc_page next)
{
    if (next == page) return;
    if (next == PAGE_SWITCH || page == PAGE_SWITCH) spinner(next == PAGE_SWITCH);
    page = next;
    connection_hint(next == PAGE_WAIT || next == PAGE_GAP);
    openipc_refresh_status();
}

/* In the N3 status page the title is copied from the last DJI product
 * on construction and on reload. Change only this view's caption. The
 * underlying product name is shared with pairing and all other menus. */
static void *status_title(void *self, void *fallback)
{
    if (page == PAGE_DJI || !self) return fallback;
    void *type = NULL;
    memcpy(&type, self, sizeof type);
    if (!type || type != tg_sym("__vmt_DuStatusMenuStatusMenu")) return fallback;
    void *(*str)(const char *) = tg_sym("EwNewStringAnsi");
    void *s = str ? str("OpenIPC") : NULL;
    return s ? s : fallback;
}

API void MxBindableMenu_OnSetCaption(void *menu, void *text)
{
    void (*original)(void *, void *) =
        tg_sym_next("MxBindableMenu_OnSetCaption", MxBindableMenu_OnSetCaption);
    if (original) original(menu, status_title(menu, text));
}

API void DuStatusMenuStatusMenu_Reload(void *menu)
{
    void (*original)(void *) =
        tg_sym_next("DuStatusMenuStatusMenu_Reload", DuStatusMenuStatusMenu_Reload);
    if (original) original(menu);
    void *title = status_title(menu, NULL);
    if (title) MxBindableMenu_OnSetCaption(menu, title);
}

/* Append to the existing Status list. Keep every original row before
 * ours, with its original index, priority, icon and action. Only the
 * current EW pass consumes item data, no weak view references are kept. */
static bool status_built;
static bool include_source(int n)
{
    return page != PAGE_DJI && page != PAGE_SWITCH && n >= 0 && n < 128 &&
           openipc_selected_channel() && tg_sym("__vmt_MxBindableMenuItemData") &&
           tg_sym("EwNewObjectIndirect") && tg_sym("EwNewStringUtf8") && tg_sym("EwShareString") &&
           tg_sym("EwLoadResource") && tg_sym("DuImageNotificationDot") &&
           tg_sym("DuImageCameraIconBitmap") && tg_sym("__vmt_ResourcesBitmap") &&
           tg_sym("MxBindableMenuItemIndexedImageValue_OnSetBitmap") && openipc_tile_init();
}

API int DuStatusMenuStatusMenuDataSource_Size(void *source)
{
    int (*original)(void *) = tg_sym_next("DuStatusMenuStatusMenuDataSource_Size",
                                        DuStatusMenuStatusMenuDataSource_Size);
    if (!original) return 0;
    int rows = original(source);
    return include_source(rows) ? rows + 1 : rows;
}

API void *DuStatusMenuStatusMenuDataSource_At(void *source, int index)
{
    void *(*original)(void *, int) = tg_sym_next("DuStatusMenuStatusMenuDataSource_At",
                                                DuStatusMenuStatusMenuDataSource_At);
    if (!original) return NULL;
    if (page != PAGE_DJI && page != PAGE_SWITCH && index >= 0) {
        int (*size)(void *) = tg_sym_next("DuStatusMenuStatusMenuDataSource_Size",
                                         DuStatusMenuStatusMenuDataSource_Size);
        if (size && index == size(source) && include_source(index)) {
            void *item = openipc_status_item(page, openipc_selected_channel());
            if (item) status_built = true;
            return item;
        }
    }
    return original(source, index);
}

/* Ask the native list's property observers to reread the data source on
 * transitions only. Do not modify notifications or filter DJI messages. */
void openipc_refresh_status(void)
{
    if (!status_built) return;
    status_built = false;
    struct ref { void *object, *getter, *setter; };
    void *(*get)(void *, void *) = tg_sym("EwGetAutoObject");
    struct ref (*reference)(void *, void *, void *) = tg_sym("EwNewRef");
    void (*notify)(struct ref, int) = tg_sym("EwNotifyRefObservers");
    void *key = tg_sym("MxNotificationgStatusNotifications");
    void *vmt = tg_sym("__vmt_MxNotificationStatusNotifications");
    void *read = tg_sym("MxNotificationStatusNotifications_OnGetStatusList");
    void *write = tg_sym("MxNotificationStatusNotifications_OnSetStatusList");
    if (!get || !reference || !notify || !key || !vmt || !read || !write) return;
    void *model = get(key, vmt);
    if (model) notify(reference(model, read, write), 0);
}
