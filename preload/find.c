/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* N3. Find My Drone uses the original rolling recorder, ID 1.
 * The media service keeps the clip and publishes its playback item. */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdatomic.h>
#include "tg_sym.h"
#include "diagnostics.h"
#include "find.h"
#include "find_gate.h"
#include "playback.h"
#include "recorder.h"
#include "session.h"

enum { BG_RECORD = 1 };
typedef int (*record_fn)(void *);
#define STOP_BG _ZN13RecordManager12stopBgRecordEv
#define STOP_NAME "_ZN13RecordManager12stopBgRecordEv"
__attribute__((visibility("default"))) int STOP_BG(void *manager);

static struct {
    const tg_host *host;
    void **instance;
    int (*state)(void *, int);
    record_fn start, stop;
    uintptr_t source_check;
} bg;
static atomic_bool available;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct find_input latest;
static struct find_lease lease;
static unsigned stops;
#if OPENIPC_DEBUG
static uint64_t observed_viewer;
static int observed_state;
#endif

void openipc_find_prepare(const tg_host *host, enum n3_build build)
{
    if (atomic_load(&available)) return;
    /* Only this return site in bgRecTask is the periodic source check.
     * Other stops, including the other build's offset, belong to DJI. */
    uintptr_t source_check;
    switch (build) {
    case N3_0900: source_check = 0x4bc; break;
    case N3_1500: source_check = 0x4dc; break;
    default: return;
    }
    bg.host = host;
    bg.instance = tg_sym("_ZN13RecordManager9mInstanceE");
    bg.state = tg_sym("_ZN13RecordManager18getRecordStateByIDE21media_rec_record_id_e");
    bg.start = tg_sym("_ZN13RecordManager13startBgRecordEv");
    bg.stop = tg_sym_next(STOP_NAME, STOP_BG);
    void *task = tg_sym("_ZN13RecordManager9bgRecTaskEPv");
    if (!bg.instance || !bg.state || !bg.start || !bg.stop || !task) {
        TG_LOG(host, TG_WARN, "OpenIPC Find My Drone unavailable");
        return;
    }
    bg.source_check = (uintptr_t)task + source_check;
    atomic_store(&available, true);
}

bool openipc_find_owned(void)
{
    pthread_mutex_lock(&lock);
    bool owned = lease.owned;
    pthread_mutex_unlock(&lock);
    return owned;
}

/* Only the scheduler's periodic DJI-source check needs a live OpenIPC
 * source. Every explicit stop, stale observer, replay or other owner
 * goes straight to DJI. Never call a media function under our mutex. */
static int request_stop(void *manager, uintptr_t caller)
{
    if (!atomic_load(&available)) {
        record_fn original = tg_sym_next(STOP_NAME, STOP_BG);
        return original ? original(manager) : -1;
    }
    bool check = caller == bg.source_check && manager && manager == *bg.instance;
    int state = check ? bg.state(manager, BG_RECORD) : REC_UNKNOWN;
    pthread_mutex_lock(&lock);
    struct find_input s = latest;
    s.manager = (uintptr_t)manager;
    s.now = session_ms();
    s.state = state;
    s.playback = s.playback || openipc_playback_ticket();
    bool retain = find_live_source(&lease, s, check);
#if OPENIPC_DEBUG
    bool released = !retain && lease.owned && lease.manager == s.manager;
#endif
    if (!retain) {
        ++stops;
        find_release_to_stock(&lease, s.manager);
    }
    pthread_mutex_unlock(&lock);
#if OPENIPC_DEBUG
    if (released)
        OPENIPC_INFO(bg.host, "OpenIPC Find My Drone handed back periodic=%d age_ms=%llu",
               check, (unsigned long long)(s.now - s.picture));
#endif
    return retain ? 0 : bg.stop(manager);
}

__attribute__((noinline)) int STOP_BG(void *manager)
{
    return request_stop(manager, (uintptr_t)__builtin_return_address(0));
}

void openipc_find_step(struct meter_sample sample, bool allowed)
{
    if (!atomic_load(&available)) return;
    if (!allowed && !openipc_find_owned()) {
        pthread_mutex_lock(&lock);
        lease.window = (struct find_window){0};
        latest.permitted = false;
        pthread_mutex_unlock(&lock);
        return;
    }
    void *manager = *bg.instance;
    int state = manager ? bg.state(manager, BG_RECORD) : REC_UNKNOWN;
    struct find_input s = {
        .manager = (uintptr_t)manager, .viewer = sample.token,
        .picture = sample.at, .since = sample.since, .now = session_ms(),
        .stream = openipc_record_source(), .state = state,
        .clean = sample.clean, .permitted = allowed, .live = openipc_record_live(),
        .playback = openipc_playback_ticket() != 0
    };
#if OPENIPC_DEBUG
    if (s.permitted && (observed_viewer != s.viewer || observed_state != state)) {
        observed_viewer = s.viewer;
        observed_state = state;
        OPENIPC_INFO(bg.host, "OpenIPC Find My Drone state=%d source=%d", state, s.stream);
    }
#endif
    pthread_mutex_lock(&lock);
    latest = s;
    enum find_command command = find_step(&lease, s);
    unsigned revision = stops;
    bool retry = lease.retry != 0;
    pthread_mutex_unlock(&lock);
    if (command == FIND_NONE || !manager || manager != *bg.instance) return;
    if (command == FIND_BEGIN && (!openipc_record_live() || !find_attached(s) ||
        openipc_playback_ticket() || !picture_recent(s.picture, session_ms()) ||
        bg.state(manager, BG_RECORD) != REC_IDLE)) return;
    int rc = command == FIND_BEGIN ? bg.start(manager) : bg.stop(manager);
    pthread_mutex_lock(&lock);
    /* A synchronous stop during a media request still wins. */
    if (revision == stops) find_ack(&lease, s, command, rc);
    else if (command == FIND_BEGIN) find_ack(&lease, s, command, -1);
    pthread_mutex_unlock(&lock);
    if (!retry || !rc)
        OPENIPC_RESULT(bg.host, !rc, "OpenIPC Find My Drone %s result=%d state=%d",
               command == FIND_BEGIN ? "start" : "stop", rc,
               manager == *bg.instance ? bg.state(manager, BG_RECORD) : REC_UNKNOWN);
}
