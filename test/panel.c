/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Run the complete Quick Bar -> recording command path against in-memory
 * objects. Neither a file nor an EW or media service is involved. */
#define _GNU_SOURCE
#define _DEFAULT_SOURCE
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include "storage.h"
#include "session.h"

static bool detached = true, inserted = true, busy;
static int volume_state = CARD_READY;
static uint64_t now = 10000;
static uint64_t late;
static uint64_t mock_now(void) { return now; }
static bool card_detached(void) { return detached; }
static enum panel_card physical_card(void)
{
    now += late;
    return detached ? volume_state : CARD_SHARED;
}
#define session_ms mock_now
#include "../preload/recorder.c"

static int object, widget, camera, starts, stops, delegated, panel_state;
static int current_id = NORMAL_RECORD, current_state = REC_IDLE, bg_state = REC_IDLE;
static int input = WIRELESS_STREAM;
static int expected_input = PANEL_STREAM;
static bool reject_route;
static int read_error, storage_calls;
static struct media_volumes disks = {
    .selected = 0,
    .slot = {
        {.index = 0, .status = 1, .root = N3_CARD_PATH},
        {.index = 1, .status = 1, .root = "/mnt/media_rw/emulated"}
    }
};
static void *handle = &object;
static void *client(void *h) { assert(h == handle); return h; }
static int query(void *h, struct media_volumes *result)
{
    assert(h == handle);
    *result = disks;
    ++storage_calls;
    return read_error;
}
static void *get_model(void *key, void *type) { assert(key && type); return &object; }
static unsigned char is_inserted(void *o) { assert(o == &object); return inserted; }
static unsigned char no(void *o) { assert(o == &object); return 0; }
static int status(void *o) { assert(o == &object); return 0; }
static int local_id(void *o) { assert(o == handle); return current_id; }
static int state(void *o) { assert(o == handle); return current_state; }
static int by_id(void *o, int id) { assert(o == handle && id == 1); return bg_state; }
static int source(int *v) { *v = input; return 0; }
static unsigned changes;
static bool route_source(void *p, int stream_type, bool save)
{
    assert(p == handle && !save && current_state == REC_IDLE && bg_state == REC_IDLE);
    if (reject_route) return true; /* only the readback proves the requested source */
    input = stream_type;
    ++changes;
    return true;
}
static int start(void *o)
{
    assert(o == handle && current_id == 0 && current_state == REC_IDLE && detached && inserted &&
           input == expected_input && volume_state == CARD_READY && !busy && !read_error && disks.selected == 0);
    ++starts;
    current_state = REC_STARTING;
    return 0;
}
static int stop(void *o)
{
    assert(o == handle && current_id == 0 && current_state == REC_RUNNING);
    ++stops;
    current_state = REC_STOPPING;
    return 0;
}
static void update(void *obj, int s) { assert(obj == &object); panel_state = s; }
static void original(void *self, void *sender) { (void)self; (void)sender; ++delegated; }
bool openipc_selected(void) { return true; }
bool openipc_aircraft_busy(void) { return busy; }
static void *tg_sym_next(const char *name, void *current)
{
    (void)current;
    if (strstr(name, "_onRecording")) return original;
    return NULL;
}
static void *tg_sym(const char *name)
{
    if (strstr(name, "setStreamTypeSynchronously")) return route_source;
    if (strstr(name, "getRecordStateByID")) return by_id;
    if (strstr(name, "getGogglesRecordID")) return local_id;
    if (strstr(name, "mInstance")) return &handle;
    if (!strcmp(name, "_ZN17MediaBinderHandle9getHandleEv")) return client;
    if (!strcmp(name, "media_binder_stoGetAllDevInfo")) return query;
    if (strstr(name, "getRecState") || strstr(name, "OnGetRecordState")) return state;
    if (strstr(name, "startRecord")) return start;
    if (strstr(name, "stopRecord")) return stop;
    if (!strcmp(name, "media_service_get_stream_type")) return source;
    if (!strcmp(name, "EwGetAutoObject")) return get_model;
    if (strstr(name, "OnGetStatus")) return status;
    if (strstr(name, "OnGetInserted") || strstr(name, "OnGetisLocalSdCardNormal")) return is_inserted;
    if (strstr(name, "OnGetFormatting") || strstr(name, "OnGetPlaybackReady")) return no;
    if (strstr(name, "handleGlsRecording")) return update;
    if (strstr(name, "RecordCaptureItemWithCamcap")) return &camera;
    if (strstr(name, "RecordCaptureItem")) return &widget;
    if (strstr(name, "__vmt_") || strstr(name, "Device") ||
        !strcmp(name, "DuGalleryMenugManager")) return &object;
    return NULL;
}

static void tap(bool alternate)
{
    void *vmt = alternate ? &camera : &widget;
    if (alternate) DuQuickBarBarRunningModelController_onRecordingCamcap(&object, &vmt);
    else DuQuickBarBarRunningModelController_onRecording(&object, &vmt);
}

static void step(void)
{
    now += 250;
    openipc_record_video(true);
    openipc_record_step(now-10, now-2000);
}

static struct rec_rate fps[2];
static int writes[2];
static bool separate, reject_fps;
static unsigned char initialized(void *o) { assert(o == handle); return 1; }
static int get_fps(void *h, struct rec_params *p)
{
    assert(h == &camera && p->id < 2 && p->mask == REC_PARAM_FPS);
    assert(current_state == REC_IDLE && bg_state == REC_IDLE);
    p->fps = fps[separate ? p->id : 0];
    return 0;
}
static int set_fps(void *h, struct rec_params *p)
{
    assert(h == &camera && p->id < 2 && p->mask == REC_PARAM_FPS);
    assert(current_state == REC_IDLE && bg_state == REC_IDLE);
    assert(!p->id || separate);
    ++writes[p->id];
    if (reject_fps) return -1;
    fps[p->id] = p->fps;
    return 0;
}
static void check_rate(void)
{
    unsigned char manager[64] = {0};
    void *client_handle = &camera;
    memcpy(manager + 0x18, &client_handle, sizeof client_handle);
    handle = manager;
    native.initialized = initialized;
    native.get = get_fps;
    native.set = set_fps;
    const struct rec_rate dji = {3276800, 65536}, video = {60, 1};
    fps[0] = dji;
    /* No source change at all. Still re-clock the shared graph once. */
    bg_state = REC_RUNNING;
    openipc_record_route(104, true, PANEL_STREAM);
    assert(!writes[0]);
    bg_state = REC_IDLE;
    openipc_record_route(104, true, PANEL_STREAM);
    openipc_record_route(104, true, PANEL_STREAM);
    assert(writes[0] == 1 && !writes[1] && rec_same_rate(fps[0], video));
    bg_state = REC_STOPPING;
    openipc_record_route(0, false, -1);
    assert(writes[0] == 1);
    bg_state = REC_IDLE;
    reject_fps = true;
    openipc_record_route(0, false, -1);
    assert(rate.restore && writes[0] == 2);
    reject_fps = false;
    now += 1000;
    openipc_record_route(0, false, -1);
    assert(!rate.restore && fps[0].num == dji.num && fps[0].den == dji.den);
    /* Some clients expose a separate clock for the background sink. */
    separate = true;
    fps[1] = (struct rec_rate){50000, 1000};
    openipc_record_route(105, true, WIRELESS_STREAM);
    assert(writes[1] == 1 && rec_same_rate(fps[1], video));
    openipc_record_route(105, true, PANEL_STREAM);
    fps[1] = (struct rec_rate){30, 1}; /* another client's new value */
    openipc_record_route(0, false, -1);
    assert(!rate.restore && rec_same_rate(fps[0], dji) && fps[1].num == 30 && writes[1] == 1);
    fps[1].den = 0;
    int saved = writes[0];
    openipc_record_route(106, true, PANEL_STREAM);
    assert(writes[0] == saved && !rate.restore);
    openipc_record_route(0, false, -1);
    handle = &object;
}
int main(void)
{
    assert(panel_target(NULL, query) == TARGET_UNKNOWN && !storage_calls);
    assert(panel_target(handle, NULL) == TARGET_UNKNOWN && !storage_calls);
    assert(panel_target(handle, query) == TARGET_SD_READY);
    disks.selected = 1;
    assert(panel_target(handle, query) == TARGET_OTHER);
    disks.selected = 4;
    assert(panel_target(handle, query) == TARGET_UNKNOWN);
    disks.selected = 0;
    struct storage_entry original_card = disks.slot[0];
    disks.slot[0].index = 1;
    assert(panel_target(handle, query) == TARGET_UNKNOWN);
    disks.slot[0].index = 0;
    disks.slot[0].status = 0;
    assert(panel_target(handle, query) == TARGET_SD_OFFLINE);
    disks.slot[0].status = 1;
    strcpy(disks.slot[0].root, N3_CARD_PATH "/");
    assert(panel_target(handle, query) == TARGET_SD_READY);
    strcpy(disks.slot[0].root, N3_CARD_PATH "0");
    assert(panel_target(handle, query) == TARGET_OTHER);
    memset(disks.slot[0].root, 'z', sizeof disks.slot[0].root);
    assert(panel_target(handle, query) == TARGET_UNKNOWN);
    disks.slot[0] = original_card;
    read_error = 1;
    assert(panel_target(handle, query) == TARGET_UNKNOWN);
    read_error = 0;
    openipc_record_prepare(NULL);
    openipc_record_route(99, false, PANEL_STREAM);
    assert(!changes); /* no confirmed video frames */
    bg_state = REC_RUNNING;
    openipc_record_route(99, true, PANEL_STREAM);
    assert(!changes); /* foreign clip */
    bg_state = REC_IDLE;
    current_state = REC_STARTING;
    openipc_record_route(99, true, PANEL_STREAM);
    assert(!changes);
    current_state = REC_IDLE;
    reject_route = true;
    openipc_record_route(99, true, PANEL_STREAM);
    step();
    tap(false);
    step();
    assert(!starts && !changes && quick_action() == REC_UNAVAILABLE);
    assert(openipc_record_source() == -1);
    reject_route = false;
    now += 1000;
    openipc_record_route(99, true, PANEL_STREAM);
    assert(changes == 1 && input == PANEL_STREAM && openipc_record_source() == input);
    bg_state = REC_RUNNING;
    openipc_record_route(0, false, -1);
    assert(changes == 1);
    bg_state = REC_IDLE;
    openipc_record_route(0, false, -1);
    assert(changes == 2 && input == WIRELESS_STREAM);
    input = PANEL_STREAM; /* already chosen by DJI */
    openipc_record_route(101, true, PANEL_STREAM);
    openipc_record_route(0, false, -1);
    assert(changes == 2 && input == PANEL_STREAM);
    assert(openipc_record_idle());
    openipc_record_route(101, true, PANEL_STREAM);
    /* No clip from a pulse alone, or previous session's live state. */
    openipc_record_video(true);
    openipc_record_step(now-401, now-1000);
    tap(false);
    assert(!starts && !delegated && panel_state == REC_IDLE);
    step();
    assert(quick_action() == REC_READY);
    void *row[0x260 / sizeof(void *)] = {0};
    /* A photo slot on the same widget must retain the DJI camera icon. */
    assert(DuQuickBarRecordCaptureItem_configFrameNumber(row) == 1);
    assert(DuQuickBarRecordCaptureItemWithCamcap_configFrameNumber(row) == 1);
    row[0x258 / sizeof(void *)] = DuQuickBarBarRunningModelController_onRecording;
    assert(!DuQuickBarRecordCaptureItem_configFrameNumber(row));
    row[0x258 / sizeof(void *)] = DuQuickBarBarRunningModelController_onRecordingCamcap;
    assert(!DuQuickBarRecordCaptureItemWithCamcap_configFrameNumber(row));
    tap(false);
    tap(false);
    assert(!starts && openipc_record_changing());
    step();
    assert(starts == 1 && current_state == REC_STARTING);
    openipc_record_step(0, 0);
    current_state = REC_RUNNING;
    step();
    assert(stops == 1 && current_state == REC_STOPPING && !openipc_record_idle());
    current_state = REC_IDLE;
    step();
    assert(starts == 1 && openipc_record_idle()); /* no restart on recovery */
    tap(true);
    step();
    current_state = REC_RUNNING;
    step();
    DuQuickBarBarRunningModelController_onUpdateRecording(&object, NULL);
    assert(starts == 2 && panel_state == REC_RUNNING && quick_action() == REC_ACTIVE);
    tap(true);
    step();
    assert(stops == 2);
    current_state = REC_IDLE;
    step();
    /* The USB role can change between a confirmed tap and the worker. */
    tap(false);
    detached = false;
    step();
    assert(starts == 2 && quick_action() == REC_UNAVAILABLE);
    int before = storage_calls;
    now += 3001;
    step();
    assert(storage_calls == before);
    detached = true;
    now += 3001;
    step();
    tap(false);
    late = 450;
    step();
    late = 0;
    assert(starts == 2); /* stale by the time the volume check returned */
    step();
    tap(false);
    inserted = false;
    step();
    assert(starts == 2);
    inserted = true;
    step();
    tap(true);
    input = 0;
    step();
    assert(starts == 2);
    input = PANEL_STREAM;
    now += 3001;
    step();
    /* The stock client can change destinations between a tap and the
     * worker, even though the physical mount and SD model remain valid. */
    assert(quick_action() == REC_READY);
    tap(false);
    disks.selected = 1;
    step();
    tap(false);
    assert(starts == 2 && !delegated && quick_action() == REC_UNAVAILABLE);
    disks.selected = 0;
    now += 3001;
    step();
    tap(true);
    read_error = 1;
    step();
    assert(starts == 2 && quick_action() == REC_UNAVAILABLE);
    read_error = 0;
    now += 3001;
    step();
    busy = true;
    tap(false);
    step();
    assert(starts == 2 && delegated == 1);
    busy = false;
    /* Another client's normal recording and the background recorder
     * are never stopped by our dropout, release or playback request. */
    current_state = REC_RUNNING;
    bg_state = REC_RUNNING;
    openipc_record_step(0, 0);
    assert(!openipc_record_idle() && stops == 2);
    current_state = REC_IDLE;
    assert(!openipc_record_idle());
    openipc_record_end();
    assert(starts == 2 && stops == 2 && bg_state == REC_RUNNING);

    /* Both IDs share the composited panel. Neither a USB handoff nor
     * a manual stop may reroute ID 1 or change the saved OSD setting. */
    bg_state = REC_IDLE;
    input = WIRELESS_STREAM;
    step();
    openipc_record_route(102, true, PANEL_STREAM);
    assert(input == PANEL_STREAM && changes == 3);
    bg_state = REC_RUNNING;
    step();
    tap(false);
    step();
    assert(starts == 3 && current_state == REC_STARTING);
    current_state = REC_RUNNING;
    openipc_record_route(102, true, WIRELESS_STREAM);
    step();
    assert(quick_action() == REC_ACTIVE && openipc_record_source() == PANEL_STREAM);
    tap(false);
    step();
    assert(stops == 3 && current_state == REC_STOPPING && bg_state == REC_RUNNING);
    current_state = REC_IDLE;
    step();
    openipc_record_route(102, true, WIRELESS_STREAM);
    assert(input == PANEL_STREAM && changes == 3 && quick_action() == REC_READY);
    tap(true);
    step();
    assert(starts == 4 && current_state == REC_STARTING);
    current_state = REC_RUNNING;
    step();
    detached = false;
    now += 3001;
    step();
    assert(stops == 4 && current_state == REC_STOPPING);
    current_state = REC_IDLE;
    step();
    tap(false);
    step();
    assert(quick_action() == REC_UNAVAILABLE && starts == 4 && delegated == 1);
    openipc_record_route(0, false, -1);
    assert(changes == 3 && input == PANEL_STREAM && bg_state == REC_RUNNING);
    bg_state = REC_IDLE;
    openipc_record_route(0, false, -1);
    assert(changes == 4 && input == WIRELESS_STREAM);

    /* DJI used panel capture. A clean request must wait for a clean
     * viewer, survive a pending tap and revert to DJI's input on exit. */
    input = PANEL_STREAM;
    detached = true;
    now += 3001;
    openipc_record_route(103, true, rec_target(false, false));
    step();
    assert(quick_action() == REC_UNAVAILABLE && !openipc_record_changing());
    openipc_record_route(103, true, rec_target(false, true));
    step();
    assert(changes == 5 && openipc_record_source() == WIRELESS_STREAM);
    expected_input = WIRELESS_STREAM;
    tap(true);
    openipc_record_route(103, true, PANEL_STREAM);
    step();
    assert(starts == 5 && current_state == REC_STARTING);
    current_state = REC_RUNNING;
    openipc_record_route(103, true, PANEL_STREAM);
    step();
    assert(stops == 4 && changes == 5 && quick_action() == REC_ACTIVE);
    tap(true);
    step();
    assert(stops == 5 && current_state == REC_STOPPING);
    current_state = REC_IDLE;
    step();
    openipc_record_route(103, true, PANEL_STREAM);
    assert(changes == 6 && openipc_record_source() == PANEL_STREAM);
    openipc_record_route(103, true, WIRELESS_STREAM);
    openipc_record_route(0, false, -1);
    assert(changes == 8 && input == PANEL_STREAM && openipc_record_source() == -1);
    check_rate();
    return 0;
}
