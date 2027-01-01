/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Stock Quick Bar / RecordManager integration. The entry points are also
 * used by tinkerglass-mod-analog and OpenOFDM/tinkerglass-mod-fpvos.
 * The media service owns the clip and album. The quick bar remains the
 * stock view, including the tap, its action outlet and the drawer timer. */
#define _GNU_SOURCE
#include <stdatomic.h>
#include "aircraft.h"
#include "storage.h"
#include "record_gate.h"
#include "meter.h"
#include "record_rate.h"
#include "recorder.h"
#include "session.h"
#include "tg_sym.h"

#define API __attribute__((visibility("default")))
static struct {
    const tg_host *host;
    void **instance, **binder;
    void *(*media)(void *);
    volume_reader volumes;
    int (*id)(void *), (*state)(void *), (*start)(void *), (*stop)(void *), (*source)(int *);
    bool supported;
} native;
static atomic_int button, intent;
static atomic_bool frames, card, writing;
static struct rec_lease lease;
static bool first, was_live;
static uint64_t refresh;
static int stream, volume;
static enum stock_target destination;
static struct record_stats {
    unsigned volumes, targets, starts, running, ends;
    bool ready, panel_live;
    uint64_t longest;
    uint32_t fps[2];
} stats;

static void read_panel_rates(void *rm, int bg)
{
    if (!rm || bg != REC_IDLE || native.id(rm) != NORMAL_RECORD ||
        native.state(rm) != REC_IDLE || stream != PANEL_STREAM) return;
    unsigned char (*init)(void *) = tg_sym("_ZN13RecordManager12getInitStateEv");
    read_panel_params get = tg_sym("media_recorder_get_param");
    if (!get || !init || !init(rm)) return;
    void *handle = NULL;
    /* Same initialized client the stock RecordManager uses on this build. */
    memcpy(&handle, (const char *)rm + 0x18, sizeof handle);
    for (unsigned id = 0; id < 2; ++id) stats.fps[id] = panel_rate(handle, id, get);
}

static void *model(const char *object, const char *vmt)
{
    void *(*get)(void *, void *) = tg_sym("EwGetAutoObject");
    void *name = tg_sym(object), *type = tg_sym(vmt);
    return get && name && type ? get(name, type) : NULL;
}

static int flag(void *object, const char *name)
{
    unsigned char (*value)(void *) = tg_sym(name);
    return object && value ? value(object) : -1;
}

/* Sample stock properties on the UI thread. Do not retain EW objects
 * across a collection, access the filesystem or call a binder here. */
static bool stock_card(bool report)
{
    void *sd = model("DeviceGndSDCardgSDCardInfo", "__vmt_DeviceGndSDCardSDCardInfo");
    void *gallery = model("DuGalleryMenugManager", "__vmt_DuGalleryMenuManager");
    int (*status)(void *) = tg_sym("DeviceGndSDCardSDCardInfo_OnGetStatus");
    int state = sd && status ? status(sd) : -1;
    int inserted = flag(sd, "DeviceGndSDCardSDCardInfo_OnGetInserted");
    int format = flag(sd, "DeviceGndSDCardSDCardInfo_OnGetFormatting");
    int normal = flag(gallery, "DuGalleryMenuManager_OnGetisLocalSdCardNormal");
    if (report) {
        void *bg = model("DeviceMiscgBgRecord", "__vmt_DeviceMiscBgRecord");
        TG_LOG(native.host, TG_INFO, "OpenIPC SD inserted=%d status=%d format=%d normal=%d background_ready=%d",
               inserted, state, format, normal, flag(bg, "DeviceMiscBgRecord_OnGetPlaybackReady"));
    }
    return state == 0 && inserted == 1 && format == 0 && normal == 1;
}

void openipc_record_video(bool live)
{
    if (!native.supported) return;
    atomic_store(&card, live && stock_card(false));
    atomic_store(&frames, live);
    if (!live) {
        atomic_store(&intent, REC_NONE);
        atomic_store(&button, REC_UNAVAILABLE);
    }
}

void openipc_record_prepare(const tg_host *host)
{
    native.host = host;
    native.instance = tg_sym("_ZN13RecordManager9mInstanceE");
    native.id = tg_sym("_ZN13RecordManager18getGogglesRecordIDEv");
    native.state = tg_sym("_ZN13RecordManager11getRecStateEv");
    native.start = tg_sym("_ZN13RecordManager11startRecordEv");
    native.stop = tg_sym("_ZN13RecordManager10stopRecordEv");
    native.source = tg_sym("media_service_get_stream_type");
    native.binder = tg_sym("_ZN17MediaBinderHandle9mInstanceE");
    native.media = tg_sym("_ZN17MediaBinderHandle9getHandleEv");
    native.volumes = tg_sym("media_binder_stoGetAllDevInfo");
    native.supported = native.instance && native.id && native.state &&
                       native.start && native.stop && native.source;
    atomic_store(&button, REC_UNAVAILABLE);
    atomic_store(&intent, REC_NONE);
    atomic_store(&frames, false);
    atomic_store(&card, false);
    atomic_store(&writing, false);
    first = true;
    destination = TARGET_UNKNOWN;
    stats = (struct record_stats){0};
    was_live = false;
    refresh = 0;
    lease = (struct rec_lease){0};
    if (native.supported) stock_card(true);
    else TG_LOG(host, TG_WARN, "OpenIPC stock recorder unavailable");
}

void openipc_record_step(uint64_t picture, uint64_t since)
{
    if (!native.supported) return;
    bool live = picture_recent(picture, session_ms()) && since && since < picture && atomic_load(&frames);
    if (atomic_load(&intent) != REC_NONE) atomic_store(&writing, true);
    enum rec_intent tap = atomic_exchange(&intent, REC_NONE);
    if (!first && !live && !was_live && !lease.owned && !atomic_load(&writing)) return;
    void *rm = *native.instance;
    uint64_t now = session_ms();
    if (first || live != was_live || tap == REC_BEGIN || now >= refresh) {
        volume = physical_card();
        destination = TARGET_UNKNOWN;
        /* A mounted card can coexist with an entirely different active
         * destination. Query the stock media client in the observer, once
         * at entry and again on eligibility, an actual tap and recording.
         * No binder poll while the host keeps the SD card. */
        if (first || volume == CARD_READY) {
            void *client = native.binder ? *native.binder : NULL;
            if (client && native.media)
                destination = panel_target(native.media(client), native.volumes);
            stats.targets |= 1u << destination;
        }
        stream = -1;
        if (native.source(&stream)) stream = -1;
        refresh = now + (lease.owned ? 1000 : 3000);
    }
    struct rec_sample s = {
        .manager = (uintptr_t)rm,
        .id = rm ? native.id(rm) : -1, .state = rm ? native.state(rm) : REC_UNKNOWN,
        .stream = stream,
        .media_ok = volume == CARD_READY && destination == TARGET_SD_READY && atomic_load(&card),
        .frames = live && atomic_load(&frames) && picture_recent(picture, session_ms())
    };
    if (first) {
        int (*by_id)(void *, int) = tg_sym("_ZN13RecordManager18getRecordStateByIDE21media_rec_record_id_e");
        int bg = rm && by_id ? by_id(rm, 1) : -1;
        read_panel_rates(rm, bg);
        TG_LOG(native.host, TG_INFO, "OpenIPC recorder id=%d state=%d source=%d card=%d target=%d background_state=%d",
               s.id, s.state, stream, volume, destination, bg);
        first = false;
    }
    if (s.frames && s.stream == PANEL_STREAM) {
        stats.panel_live = true;
        if (picture - since > stats.longest) stats.longest = picture - since;
    }
    stats.volumes |= 1u << volume;
    stats.ready |= rec_available(s) && s.state == REC_IDLE;
    if (lease.owned && s.state == REC_RUNNING) stats.running = 1;
    was_live = live;
    enum rec_intent action = rec_decide(&lease, s, tap, now);
    if (action != REC_NONE && rm && rm == *native.instance && native.id(rm) == NORMAL_RECORD) {
        int rc;
        if (action == REC_BEGIN) {
            if (!atomic_load(&frames) || !atomic_load(&card) || !card_detached() ||
                native.state(rm) != REC_IDLE || !picture_recent(picture, session_ms())) {
                atomic_store(&button, REC_UNAVAILABLE);
                atomic_store(&writing, false);
                return;
            }
            rc = native.start(rm);
        } else {
            rc = native.stop(rm);
        }
        if (!lease.retry || !rc)
            TG_LOG(native.host, rc ? TG_WARN : TG_INFO, "OpenIPC recorder %s result=%d",
                   action == REC_BEGIN ? "start" : "stop", rc);
        rec_ack(&lease, s.manager, action, rc, session_ms());
        if (action == REC_BEGIN && !rc) ++stats.starts;
        if (action == REC_END && !rc) ++stats.ends;
        s.state = rm == *native.instance ? native.state(rm) : REC_UNKNOWN;
    }
    atomic_store(&writing, lease.owned || s.state == REC_RUNNING ||
                           s.state == REC_STARTING || s.state == REC_STOPPING);
    atomic_store(&button, rec_feedback(&lease, s));
}

void openipc_record_end(void)
{
    uint64_t deadline = session_ms() + 6500;
    while (lease.owned && session_ms() < deadline) {
        openipc_record_step(0, 0);
        if (lease.owned) usleep(125000);
    }
    if (lease.owned) TG_LOG(native.host, TG_WARN, "OpenIPC recorder stop unconfirmed");
    if (!first)
        TG_LOG(native.host, TG_INFO,
               "OpenIPC panel volumes=%x targets=%x ready=%d starts=%u running=%u stops=%u rate_milli=%u,%u live=%d span_ms=%llu",
               stats.volumes, stats.targets, stats.ready, stats.starts, stats.running, stats.ends, stats.fps[0], stats.fps[1],
               stats.panel_live, (unsigned long long)stats.longest);
    atomic_store(&button, REC_UNAVAILABLE);
}

bool openipc_record_changing(void)
{
    int state = atomic_load(&button);
    return atomic_load(&intent) != REC_NONE || state == REC_PENDING || state == REC_ACTIVE ||
           atomic_load(&writing);
}

bool openipc_record_idle(void)
{
    if (lease.owned) return false;
    if (!native.supported) return true;
    void *rm = *native.instance;
    int (*by_id)(void *, int) = tg_sym("_ZN13RecordManager18getRecordStateByIDE21media_rec_record_id_e");
    return rm && by_id && native.state(rm) == REC_IDLE && by_id(rm, 1) == REC_IDLE;
}

static enum rec_button quick_action(void)
{
    if (!openipc_selected() || !native.supported || openipc_aircraft_busy())
        return REC_UNAVAILABLE;
    enum rec_button current = atomic_load(&button);
    if (current == REC_READY && (!atomic_load(&frames) || !stock_card(false)))
        return REC_UNAVAILABLE;
    return current;
}

/* Both stock controls double as a camera shutter. Only change the
 * record icon when its native trigger really is the recording slot. */
API void DuQuickBarBarRunningModelController_onRecording(void *, void *);
API void DuQuickBarBarRunningModelController_onRecordingCamcap(void *, void *);
static int icon(void *self, const char *name, void *hook)
{
    if (self && openipc_selected() && !openipc_aircraft_busy()) {
        void *slot = NULL;
        memcpy(&slot, (const char *)self + 0x258, sizeof slot);
        if (slot == DuQuickBarBarRunningModelController_onRecording ||
            slot == DuQuickBarBarRunningModelController_onRecordingCamcap) {
            enum rec_button state = quick_action();
            if (state == REC_ACTIVE || state == REC_READY) return 0;
        }
    }
    int (*original)(void *) = tg_sym_next(name, hook);
    return original ? original(self) : 1;
}

API int DuQuickBarRecordCaptureItem_configFrameNumber(void *self)
{
    return icon(self, "DuQuickBarRecordCaptureItem_configFrameNumber",
                DuQuickBarRecordCaptureItem_configFrameNumber);
}

API int DuQuickBarRecordCaptureItemWithCamcap_configFrameNumber(void *self)
{
    return icon(self, "DuQuickBarRecordCaptureItemWithCamcap_configFrameNumber",
                DuQuickBarRecordCaptureItemWithCamcap_configFrameNumber);
}

/* Follow DeviceMiscLiveview.RecordState, the stock panel recorder's EW
 * property. The controller notifies the same Recording outlet as when
 * the user chooses goggles-only recording on a DJI aircraft. */
static bool refresh_recording(void *self)
{
    if (!self || !native.supported) return false;
    void *source = model("DeviceMiscgLiveview", "__vmt_DeviceMiscLiveview");
    int (*get)(void *) = tg_sym("DeviceMiscLiveview_OnGetRecordState");
    void (*panel)(void *, int) = tg_sym("DuQuickBarBarRunningModelController_handleGlsRecording");
    if (!source || !get || !panel) return false;
    int value = get(source);
    if (value < REC_IDLE || value > REC_STOPPING) return false;
    panel(self, value);
    return true;
}

API void DuQuickBarBarRunningModelController_onUpdateRecording(void *self, void *sender)
{
    if (openipc_selected() && !openipc_aircraft_busy() && refresh_recording(self)) return;
    void (*original)(void *, void *) = tg_sym_next("DuQuickBarBarRunningModelController_onUpdateRecording",
                                                  DuQuickBarBarRunningModelController_onUpdateRecording);
    if (original) original(self, sender);
}

/* At the stock record command only. Leave capture/photo and commands
 * from other controls alone. No filesystem, Binder or waits on EW. */
static bool request_panel(void *self, void *sender, const char *widget)
{
    if (!sender || !openipc_selected()) return false;
    void *type = NULL;
    memcpy(&type, sender, sizeof type);
    if (!type || type != tg_sym(widget)) return false;
    enum rec_button state = quick_action();
    /* A disabled OpenIPC button must not fall through to a stock
     * camera/recorder command with a different destination. The native
     * card model and its alerts are still active. Give a real DJI link
     * its normal command path even during an OpenIPC handover. */
    if (state == REC_UNAVAILABLE || state == REC_PENDING) {
        if (openipc_aircraft_busy()) return false;
        /* onTap has already toggled a tentative selection. Resync from
         * the recorder, never display a successful tap as a running REC. */
        refresh_recording(self);
        return true;
    }
    int empty = REC_NONE;
    if (atomic_compare_exchange_strong(&intent, &empty, state == REC_ACTIVE ? REC_END : REC_BEGIN))
        atomic_store(&button, REC_PENDING);
    return true;
}

API void DuQuickBarBarRunningModelController_onRecording(void *self, void *sender)
{
    if (request_panel(self, sender, "__vmt_DuQuickBarRecordCaptureItem")) return;
    void (*original)(void *, void *) = tg_sym_next("DuQuickBarBarRunningModelController_onRecording",
                                                  DuQuickBarBarRunningModelController_onRecording);
    if (original) original(self, sender);
}

API void DuQuickBarBarRunningModelController_onRecordingCamcap(void *self, void *sender)
{
    if (request_panel(self, sender, "__vmt_DuQuickBarRecordCaptureItemWithCamcap")) return;
    void (*original)(void *, void *) = tg_sym_next("DuQuickBarBarRunningModelController_onRecordingCamcap",
                                                  DuQuickBarBarRunningModelController_onRecordingCamcap);
    if (original) original(self, sender);
}
