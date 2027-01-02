/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Built-in OpenIPC provider. The observer reads the viewer's small record,
 * never video or key events. A separate writer persists receiver edits. */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <time.h>
#include "tg.h"
#include "tg_sym.h"
#include "diagnostics.h"
#include "tg_request.h"
#include "tg_status.h"
#include "aircraft.h"
#include "session.h"
#include "key_import.h"
#include "channel.h"
#include "tune_guard.h"
#include "tune_writer.h"
#include "meter.h"
#include "video_model.h"
#include "record_gate.h"
#include "recorder.h"
#include "find.h"
#include "playback.h"
#include "display_guard.h"

static char control[384], radio_control[384], launch[384], console_status[384];
static uint64_t requested, retry;
static _Atomic uint64_t token, returning, acquiring;
static const tg_display_api *display;
static const tg_host *host;
static bool selected, shown, switching;
static unsigned channel, width, backoff;
/* Settings notifications come from the SDK watcher, not EW. The observer
 * reads a single complete revision and preflights it off the UI thread. */
static atomic_uint config_revision, applied_revision;
static atomic_bool radio_lease;
struct input_change {
    unsigned revision;
    struct openipc_input input;
    enum openipc_result status;
    bool idle, editing;
};
static uint64_t tuning, tune_epoch;
static _Atomic uint64_t previous_receiver;
static void persist_tune(uint64_t request);
static struct tune_writer writer = {.write = persist_tune};
static atomic_uint console_input;
static char data_dir[320];
static atomic_bool running, stopping, queued;
/* The EW queue carries a wakeup, not the play state from enqueue time.
 * Do not hold the mutex during EW, filesystem or recorder calls. */
static pthread_mutex_t snapshot_lock = PTHREAD_MUTEX_INITIALIZER;
static struct update {
    enum viewer_phase phase;
    uint64_t token, at;
    struct meter_sample measurement;
    uint64_t released, returned;
    struct input_change config;
} latest;
extern void openipc_awake(bool live);

bool openipc_selected(void)
{
    return selected;
}

bool openipc_acquiring(void)
{
    return atomic_load(&acquiring) != 0;
}

#if OPENIPC_BENCH
bool openipc_transitioning(void)
{
    return openipc_acquiring() || switching || tuning || (!selected && atomic_load(&running));
}
#endif

unsigned openipc_selected_channel(void)
{
    return selected ? channel : 0;
}

unsigned openipc_selected_width(void)
{
    return selected ? width : 0;
}

/* Only the loader calls this, once at init and then from its single
 * change watcher. Never import pairing files on the EW/decoder threads. */
static void import_key(void)
{
    if (host && !strcmp(data_dir, TG_PATH_DATA "/openipc") &&
        openipc_import_key(data_dir) < 0)
        TG_LOG(host, TG_WARN, "OpenIPC pairing file import failed. Expected a 64-byte gs.key file.");
}

void openipc_config_changed(int what)
{
    if (what & TG_CHANGED_DATA) import_key();
    if (what & TG_CHANGED_CONFIG)
        atomic_fetch_add(&config_revision, 1);
}

static bool have_key(void)
{
    int key = session_key(data_dir);
    if (key < 0) return false;
    close(key);
    return true;
}

bool openipc_aircraft_busy(void)
{
    void *(*get)(const void *, const void *) = tg_sym("EwGetAutoObject");
    int (*connected)(void *) = tg_sym("DuOSDCommonStatus_OnGetIsUavConnectedProp");
    int (*motors)(void *) = tg_sym("DuOSDCommonStatus_OnGetIsMotorUpProp");
    void *status = tg_sym("DuOSDgCommonStatus"), *type = tg_sym("__vmt_DuOSDCommonStatus");
    if (!get || !status || !type || !connected || !motors) return true;
    void *s = get(status, type);
    return !s || (connected(s) & 255) || (motors(s) & 255);
}

/* Selection belongs to the menu. A receiver stopping, a lost picture or
 * an unconnected camera must never be interpreted as a DJI selection. */
static void leave(void)
{
    if (!selected) return;
    selected = false;
    tuning = 0;
    openipc_reset_prompts();
    openipc_playback_reset();
    openipc_record_video(false);
    atomic_store(&stopping, true);
    openipc_page(PAGE_DJI);
    openipc_unbind_video();
    openipc_awake(false);
    session_cancel(control, getpid(), token);
}

bool openipc_returning(void)
{
    return atomic_load(&returning) != 0;
}

/* A cancelled session retains the video layer and the receiver until
 * its worker has drained and the supervisor has restored the stock path.
 * Revoke recording first. The observer only releases the viewer after
 * the stock recorder has finished, so a clip cannot end on wallpaper. */
bool openipc_request_return(void)
{
    if (!selected || openipc_returning() || openipc_playback_active()) return false;
    switching = false;
    tuning = 0;
    atomic_store(&returning, session_ms());
    openipc_record_video(false);
    openipc_page(PAGE_SWITCH);
    return true;
}

static bool stock_receiver_ready(void)
{
    char prop[PROP_VALUE_MAX];
    return radio_released(radio_control) &&
           __system_property_get("dji.sdrs_agent_service", prop) > 0 && !strcmp(prop, "1") &&
           __system_property_get("init.svc.dji_sdrs_agent", prop) > 0 && !strcmp(prop, "running");
}

static bool radio_restored(void)
{
    return !atomic_load(&radio_lease) || stock_receiver_ready();
}

/* A settings change invalidates an old confirmation. A transparent
 * watchdog restart of the same input keeps the confirmation valid. */
uint64_t openipc_tune_session(void)
{
    return selected && !switching && !tuning && !openipc_returning() && !openipc_playback_active() &&
           !openipc_aircraft_busy() ? tune_epoch : 0;
}

/* The aircraft stays selected across an input or channel change. Invalidate
 * only this viewer. Its lock protects the receiver and decoder until the
 * stock path is restored. Further edits while it drains replace the target,
 * never start a second RX. */
static bool change_input(struct openipc_input target)
{
    uint64_t id = atomic_load(&token);
    if (channel == target.channel && width == target.width) return true;
    /* The observer closes any native clip before revoking VIDEO0. */
    previous_receiver = id;
    tuning = session_ms();
    ++tune_epoch;
    channel = target.channel;
    width = target.width;
    atomic_store(&console_input, tune_word(target));
    retry = tuning;
    backoff = 500;
    shown = false;
    openipc_record_video(false);
    openipc_video_state(false);
    openipc_awake(false);
    /* No aircraft-switch modal over the current selector. Refresh even
     * WAIT -> WAIT so an open status list drops its old channel. */
    openipc_page(PAGE_WAIT);
    openipc_refresh_status();
    return true;
}

bool openipc_retune(struct openipc_input target)
{
    if (!tune_center(target.channel, target.width) || !openipc_tune_session() ||
        openipc_record_changing() || atomic_load(&config_revision) != atomic_load(&applied_revision))
        return false;
    if (target.channel == channel && target.width == width) return true;
    if (!change_input(target)) return false;
    atomic_store(&applied_revision, atomic_load(&config_revision));
    /* One word prevents an observer from combining two separate edits. */
    atomic_store(&writer.next, tune_word(target));
    OPENIPC_INFO(host, "OpenIPC channel confirmed ch=%u width=%u", channel, width);
    return true;
}

static void apply_config(struct input_change c, bool receiving)
{
    if (c.revision == atomic_load(&applied_revision) || c.revision != atomic_load(&config_revision) ||
        switching || !c.idle || openipc_record_changing() || tune_writing(&writer)) return;
    struct openipc_input current = {channel, width};
    enum tune_action action = tune_decide(current, c.input, shown || receiving, c.editing);
    if (c.status == OPENIPC_UNAVAILABLE) {
        openipc_input_failed(channel, false);
    } else if (action != TUNE_SAME) {
        if (action == TUNE_WAIT) return;
        if (c.status == OPENIPC_NEED_KEY) openipc_input_failed(c.input.channel, true);
        else if (action == TUNE_CONFIRM) {
            if (!openipc_tune_prompt(c.input)) return;
            /* Settings has already written the draft. Restore the active
             * pair even if Back dismisses the box without a callback.
             * Only a positive answer saves the new pair permanently. */
            atomic_store(&writer.next, tune_restore(current, c.input));
        } else {
            if (!change_input(c.input)) return;
            OPENIPC_INFO(host, "OpenIPC channel confirmed ch=%u width=%u", channel, width);
        }
    }
    atomic_store(&applied_revision, c.revision);
}

static bool launch_viewer(uint64_t now)
{
    char path[TG_REQUEST_PATH], line[96];
    int n = snprintf(line, sizeof line, "openipc.0 %d %u %llu%s\n",
                     getpid(), channel, (unsigned long long)now, width == 40 ? " --internal40" : " --internal");
    if (n <= 0 || (size_t)n >= sizeof line || !session_offer(control, getpid(), channel, now))
        return false;
    /* The state file already belongs to this token. If queueing fails,
     * retry against its cancelled offer, never against the old lease. */
    token = now;
    if (tg_request_put(launch, "openipc", line, (size_t)n, path, sizeof path) < 0) {
        session_cancel(control, getpid(), now);
        return false;
    }
    atomic_store(&radio_lease, true);
    retry = 0;
    return true;
}

/* An idle listener never needs relaunching. Only EOF, an aborted launch
 * or a dead worker comes here. Delay repeated failures up to one minute. */
static void recover(uint64_t now)
{
    if (retry && now < retry) return;
    if (!radio_released(radio_control)) return;
    if (retry && launch_viewer(now)) return;
    retry = now + backoff;
    backoff = backoff < 30000 ? backoff * 2 : 60000;
}

static void apply_phase(void *generation)
{
    /* A dismissed menu can deliver an old wakeup after a new choice.
     * Do not clear the new observer's pending bit in that case. */
    if ((uint64_t)(uintptr_t)generation != requested) return;
    pthread_mutex_lock(&snapshot_lock);
    struct update u = latest;
    pthread_mutex_unlock(&snapshot_lock);
    if (!selected || u.token != atomic_load(&token)) goto done;
    enum viewer_phase phase = u.phase;
    uint64_t handoff = atomic_load(&returning);
    if (handoff) {
        uint64_t now = session_ms();
        if (u.at >= handoff && (phase != VIEW_PLAY || now - u.at >= 750)) {
            openipc_video_state(false);
            openipc_awake(false);
        }
        enum return_action action = return_step(handoff, u.returned, u.at, now, radio_restored(),
                                                openipc_aircraft_busy());
        if (action != RETURN_WAIT) {
            bool ready = action == RETURN_COMMIT;
            leave();
            atomic_store(&returning, 0);
            OPENIPC_RESULT(host, ready, "OpenIPC DJI return ready=%d elapsed_ms=%llu",
                   ready, (unsigned long long)(now - handoff));
            openipc_finish_return(ready);
        }
        goto done;
    }
    if (openipc_aircraft_busy()) {
        /* Give a real aircraft priority. Recheck before attempting to
         * resume, without changing the user's chosen source. */
        openipc_playback_preempt();
        if (phase != VIEW_DONE) session_cancel(control, getpid(), token);
        openipc_record_video(false);
        openipc_video_state(false);
        openipc_awake(false);
        openipc_page(PAGE_DJI);
        switching = false;
        tuning = 0;
        goto done;
    }
    if (openipc_playback_active()) {
        if (phase != VIEW_PLAY || (openipc_playback_ticket() & 3) != PB_RETURN)
            openipc_record_video(false);
        if (phase != VIEW_PLAY) {
            openipc_video_state(false);
            openipc_awake(false);
            openipc_page(PAGE_PLAYBACK);
        }
        uint64_t proof = session_ms() - u.at < 750 ? u.released : 0;
        if (openipc_playback_update(proof)) goto done;
        /* A quick Back before the observer saw Start leaves the same
         * viewer live. Reacquire only after actually handing it off. */
        if (phase == VIEW_DONE) {
            shown = false;
            retry = session_ms();
            backoff = 500;
        }
    }
    apply_config(u.config, phase == VIEW_PLAY && u.token != previous_receiver);
    uint64_t now = session_ms();
    if (tuning) {
        if (u.at < tuning) goto done;
        if (u.token == previous_receiver) {
            /* Disabling a worker is not a release. Its lease may be held
             * for seconds. Consume the newest target before relaunch. */
            if (phase == VIEW_DONE && radio_restored() &&
                atomic_load(&config_revision) == atomic_load(&applied_revision) &&
                session_released(control, getpid(), u.token))
                recover(now);
            goto done;
        }
        tuning = 0;
    }
    if (phase == VIEW_PLAY && now - u.at >= 750) phase = VIEW_WAIT;
    bool live = phase == VIEW_PLAY;
    openipc_video_state(live);
    if (live) {
        unsigned kbps = meter_value(u.measurement, u.token, now);
        openipc_video_rate(kbps, kbps ? u.measurement.quality : 0);
    }
    openipc_record_video(live);
    openipc_awake(live);
    if (live) shown = true;
    if (live || (phase == VIEW_WAIT && now - u.token >= 5000)) backoff = 500;
    if (phase == VIEW_DONE) recover(now);
    if (switching && (live || (phase == VIEW_WAIT && now - requested >= 850) ||
                      now - requested >= LAUNCH_WINDOW_MS)) {
        switching = false;
        openipc_page(live ? PAGE_VIDEO : PAGE_WAIT);
        openipc_dismiss_menu();
    }
    if (!switching) openipc_page(live ? PAGE_VIDEO : shown ? PAGE_GAP : PAGE_WAIT);
done:
    atomic_store(&queued, false);
}

static bool viewer_released(uint64_t id, enum viewer_phase phase, bool idle)
{
    struct owners p;
    return session_quiesce(control, getpid(), id, phase, idle && !openipc_find_owned()) &&
           read_display_owners(&p) && permitted(p, getpid(), 0);
}

static uint64_t playback_release(uint64_t ticket, uint64_t id, enum viewer_phase phase)
{
    if (!ticket || (ticket & 3) == PB_REPLAY || ticket != openipc_playback_ticket()) return 0;
    if ((ticket & 3) == PB_RETURN && phase != VIEW_DONE) return ticket;
    bool idle = openipc_record_idle();
    if (ticket != openipc_playback_ticket()) return 0;
    if ((ticket & 3) == PB_OPENING && phase == VIEW_DONE && idle &&
        !openipc_find_owned() && session_video_released(control, getpid(), id)) {
        struct owners p;
        return read_display_owners(&p) && permitted(p, getpid(), 0) ? ticket : 0;
    }
    return viewer_released(id, phase, idle) ? ticket : 0;
}

static void persist_tune(uint64_t request)
{
    struct openipc_input target = tune_unpack((unsigned)request);
    if (!tune_save(request))
        TG_LOG(host, TG_WARN, "OpenIPC settings not saved ch=%u width=%u", target.channel, target.width);
    /* Keep the last native channel readable by earlier releases. */
    if (!(request >> 32) && tune_saved(data_dir) != target.channel)
        (void)tune_store(data_dir, target.channel);
}

/* The settings overlay owns the buttons. Show the actual receiver here
 * while its editable fields show the draft. Only transitions write flash. */
static void console_video(unsigned input)
{
    static unsigned published;
    if (published == input) return;
    if (!input) {
        unlink(console_status);
    } else {
        char text[256];
        int n = tg_status_self(text, sizeof text);
        if (n <= 0 || (size_t)n >= sizeof text) return;
        struct openipc_input active = tune_unpack(input);
        snprintf(text + n, sizeof text - n,
                 "tone=green\nvalue=Live on CH%u / %u MHz\n"
                 "detail=Retuning interrupts video. Confirm on exit.\n",
                 active.channel, active.width);
        if (tg_status_store(console_status, text)) return;
    }
    published = input;
}

/* The recorder must see a signal gap even while a menu callback waits.
 * Replace its pending snapshot instead of enqueuing another callback. */
static void *observe(void *unused)
{
    (void)unused;
    int fd = session_open(control, 0), meter = meter_listen();
    struct meter_sample measurement = {0};
    struct picture_run pictures = {0};
    struct input_change config = {0};
    unsigned record_revision = 0;
    bool record_osd = true, record_configured = false;
    for (;;) {
        usleep(OBSERVER_MS * 1000);
        tune_flush(&writer);
        if (atomic_load(&stopping)) break;
        uint64_t id = atomic_load(&token);
        if (fd < 0) fd = session_open(control, 0);
        enum viewer_phase phase = session_phase(fd, getpid(), id);
        uint64_t now = session_ms();
        if (phase == VIEW_DONE && fd >= 0) {
            close(fd);
            fd = -1;
        }
        if (phase == VIEW_PLAY) meter_read(meter, fd, id, &measurement);
        else measurement = (struct meter_sample){0};
        if (id != atomic_load(&token)) continue;
        uint64_t ticket = openipc_playback_ticket();
        bool fresh = picture_progress(&pictures, measurement, id, session_ms());
        uint64_t handoff = atomic_load(&returning);
        bool retuning = id == atomic_load(&previous_receiver);
        bool allow = !handoff && !retuning && (!ticket || (ticket & 3) == PB_RETURN) &&
                     phase == VIEW_PLAY && fresh;
        bool attached = !handoff && !retuning && !ticket && measurement.token == id &&
                        phase == VIEW_PLAY;
        console_video(attached ? atomic_load(&console_input) : 0);
        unsigned revision = atomic_load(&config_revision);
        if ((!record_configured || revision != record_revision) && openipc_read_record_osd(&record_osd)) {
            record_configured = true;
            record_revision = revision;
        }
        /* A successful background start can precede the stock state
         * transition. Do not change inputs in that interval either. */
        if (!openipc_find_owned())
            openipc_record_route(attached ? id : 0, allow,
                                 record_configured ? rec_target(record_osd, measurement.clean) : -1);
        openipc_record_step(allow ? measurement.at : 0, allow ? measurement.since : 0);
        openipc_find_step(measurement, attached && measurement.clean);
        uint64_t released = 0, returned = 0;
        if (handoff) {
            if (viewer_released(id, phase, openipc_record_released()) && radio_restored())
                returned = handoff;
        } else if (retuning) {
            if (!openipc_find_owned())
                session_quiesce(control, getpid(), id, phase, openipc_record_idle());
        } else released = playback_release(ticket, id, phase);
        if (!handoff && !ticket && revision != atomic_load(&applied_revision)) {
            bool editing = tune_editing(TG_PATH_RUN "/" TG_FILE_POPUP_LOCK);
            /* The final key may have landed just before the popup closed,
             * ahead of the watcher's next notification. Read it again. */
            if (config.revision != revision || (config.editing && !editing)) {
                config = (struct input_change){.revision = revision};
                if (!openipc_read_input(&config.input)) config.status = OPENIPC_UNAVAILABLE;
                else if (!have_key()) config.status = OPENIPC_NEED_KEY;
            }
            config.editing = editing;
            config.idle = !openipc_record_changing() && (openipc_find_owned() || openipc_record_idle());
        } else config.idle = false;
        pthread_mutex_lock(&snapshot_lock);
        latest = (struct update){phase, id, now, measurement, released, returned, config};
        pthread_mutex_unlock(&snapshot_lock);
        if (!atomic_exchange(&queued, true) && display->ui_post(apply_phase, (void *)(uintptr_t)requested))
            atomic_store(&queued, false);
    }
    if (fd >= 0) close(fd);
    if (meter >= 0) close(meter);
    console_video(0);
    uint64_t deadline = session_ms() + 6500;
    while (openipc_find_owned() && session_ms() < deadline) {
        openipc_find_step((struct meter_sample){0}, false);
        if (openipc_find_owned()) usleep(125000);
    }
    openipc_record_end();
    tune_finish(&writer);
    atomic_store(&queued, false);
    atomic_store(&running, false);
    return NULL;
}

static enum openipc_result start_input(const struct openipc_request *r, bool resumed);
static struct openipc_request incoming;
static struct input_ready input_ready;
static atomic_bool acquire_posted;
static _Atomic uint64_t available;

/* The previous input leaves through its own picker callback. Recheck its
 * selection on the UI thread before creating any OpenIPC video objects. */
static void acquire_ui(void *arg)
{
    uint64_t id = (uintptr_t)arg;
    if (id != atomic_load(&acquiring)) return;
    uint64_t now = session_ms(), proof = atomic_load(&available);
    enum return_action step = acquire_step(&input_ready, id, proof, now,
        proof && openipc_previous_idle(), openipc_aircraft_busy());
    if (step == RETURN_WAIT) {
        atomic_store(&acquire_posted, false);
        return;
    }
    atomic_store(&acquiring, 0);
    openipc_end_acquire();
    enum openipc_result result = step == RETURN_COMMIT ? start_input(&incoming, true) : OPENIPC_BUSY;
    if (result != OPENIPC_ACCEPTED) {
        openipc_page(PAGE_DJI);
        if (result == OPENIPC_BUSY) openipc_return_failed();
        else openipc_input_failed(incoming.channel, result == OPENIPC_NEED_KEY);
    }
    OPENIPC_RESULT(host, result == OPENIPC_ACCEPTED,
                   "OpenIPC input handoff result=%d elapsed_ms=%llu", result,
                   (unsigned long long)(now - id));
}

/* This short-lived worker only exists during a switch from another input.
 * It never calls EW or waits on the UI thread. */
static void *wait_previous(void *arg)
{
    uint64_t id = (uintptr_t)arg;
    while (atomic_load(&acquiring) == id) {
        usleep(100000);
        if (atomic_load(&acquiring) != id || atomic_load(&acquire_posted)) continue;
        struct owners p;
        bool ready = stock_receiver_ready() && read_display_owners(&p) && permitted(p, getpid(), 0);
        atomic_store(&available, ready ? session_ms() : 0);
        atomic_store(&acquire_posted, true);
        if (display->ui_post(acquire_ui, arg)) atomic_store(&acquire_posted, false);
    }
    return NULL;
}

static enum openipc_result acquire_previous(const struct openipc_request *r, uint64_t now)
{
    pthread_t worker;
    incoming = *r;
    input_ready = (struct input_ready){0};
    atomic_store(&acquire_posted, false);
    atomic_store(&acquiring, now);
    if (pthread_create(&worker, NULL, wait_previous, (void *)(uintptr_t)now)) {
        atomic_store(&acquiring, 0);
        return OPENIPC_UNAVAILABLE;
    }
    pthread_detach(worker);
    if (!openipc_yield_previous()) {
        atomic_store(&acquiring, 0);
        return OPENIPC_BUSY;
    }
    openipc_page(PAGE_SWITCH);
    return OPENIPC_ACCEPTED;
}

static enum openipc_result start_input(const struct openipc_request *r, bool resumed)
{
    if (!control[0] || !r || !channel_supported(r->channel) || !tune_width(r->width_mhz))
        return OPENIPC_UNAVAILABLE;
    uint64_t now = session_ms();
    if (atomic_load(&running) || openipc_acquiring() || openipc_aircraft_busy()) return OPENIPC_BUSY;
    /* The initial read also covers a choice committed before the SDK
     * watcher has seen the most recent settings file. */
    atomic_store(&applied_revision, atomic_load(&config_revision));
    struct openipc_input input;
    if (!openipc_read_input(&input)) return OPENIPC_UNAVAILABLE;
    if (!internal_channel(r->channel)) return OPENIPC_WRONG_BAND;
    if (!have_key()) return OPENIPC_NEED_KEY;
    enum input_origin origin = openipc_origin();
    /* A new owner appearing mid-switch supersedes the old request. */
    if (origin == INPUT_INVALID || (resumed && origin != INPUT_STOCK)) return OPENIPC_BUSY;
    if (origin == INPUT_OTHER) return acquire_previous(r, now);
    channel = input.channel;
    width = input.width;
    atomic_store(&console_input, tune_word(input));
    tuning = 0;
    if (!openipc_bind_video(host)) return OPENIPC_UNAVAILABLE;
    if (!launch_viewer(now)) {
        openipc_unbind_video();
        return OPENIPC_UNAVAILABLE;
    }
    openipc_record_prepare(host);
    openipc_find_prepare(host, n3_device_build());
    requested = now;
    ++tune_epoch;
    backoff = 500;
    shown = false;
    atomic_store(&stopping, false);
    atomic_store(&running, true);
    pthread_t worker;
    if (pthread_create(&worker, NULL, observe, NULL)) {
        atomic_store(&running, false);
        openipc_unbind_video();
        session_cancel(control, getpid(), token);
        return OPENIPC_UNAVAILABLE;
    }
    pthread_detach(worker);
    selected = switching = true;
    openipc_page(PAGE_SWITCH);
    return OPENIPC_ACCEPTED;
}

static enum openipc_result choose(const struct openipc_request *r)
{
    return start_input(r, false);
}

void openipc_install_service(const tg_host *h)
{
    static const struct openipc_receiver api = {choose};
    if (!h->path || !h->service_register ||
        h->service_get(OPENIPC_SERVICE, OPENIPC_SERVICE_VERSION)) return;
    host = h;
    display = h->service_get(TG_SERVICE_DISPLAY, 2);
    if (!display || !display->ui_post) return;
    char run[320], menu[320];
    const char *name = strchr(TG_FILE_LAUNCH, '/');
    if (!name || !name[1] || h->path(TG_PATH_KIND_DATA, NULL, data_dir, sizeof data_dir) <= 0 ||
        h->path(TG_PATH_KIND_RUN, NULL, run, sizeof run) <= 0 ||
        h->path(TG_PATH_KIND_RUN, "core.menu", menu, sizeof menu) <= 0) return;
    import_key();
    snprintf(launch, sizeof launch, "%s/%s", menu, name + 1);
    snprintf(control, sizeof control, "%s/" OPENIPC_VIEW_CTL, run);
    snprintf(console_status, sizeof console_status, "%s/status", run);
    snprintf(radio_control, sizeof radio_control, "%s/" OPENIPC_RADIO_CTL, run);
    if (h->service_register(OPENIPC_SERVICE, OPENIPC_SERVICE_VERSION, &api) < 0)
        control[0] = 0;
}

/* The stock slot runs after the pressed row returns. No DJI product id. */
void openipc_dismiss_menu(void)
{
    struct target { void *owner, *callback; };
    void *(*get)(const void *, const void *) = tg_sym("EwGetAutoObject");
    void (*post)(struct target, void *) = tg_sym("EwPostSignal");
    void *data = tg_sym("DuStatusMenugUavSwitchDataSource");
    void *type = tg_sym("__vmt_DuStatusMenuUavSwitchDataSource");
    void *dismiss = tg_sym("DuStatusMenuUavSwitchDataSource_DismissCurrentMenu");
    if (!control[0] || !get || !post || !data || !type || !dismiss) return;
    void *model = get(data, type);
    if (model) post((struct target){model, dismiss}, model);
}
