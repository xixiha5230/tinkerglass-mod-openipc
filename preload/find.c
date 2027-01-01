/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* N3 01.00.0900. Find My Drone uses the original rolling recorder, ID 1.
 * The media service keeps the clip and publishes its playback item. */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdatomic.h>
#include "tg_sym.h"
#include "find.h"
#include "find_gate.h"
#include "playback.h"
#include "recorder.h"
#include "session.h"

enum { BG_RECORD = 1, FPV_PAGE = 0x29, SOURCE_CHECK_RETURN = 0x4bc };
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
static uint64_t page_since;
static unsigned stops;
static uint64_t observed_viewer;
static int observed_state;

/* updateFpvState writes this flag. Read only the page flag used by
 * bgRecTask, without creating aircraft, link or flight events. */
static bool fpv_page(const void *manager)
{
    return manager && __atomic_load_n((const unsigned char *)manager + FPV_PAGE, __ATOMIC_RELAXED) == 1;
}

void openipc_find_prepare(const tg_host *host)
{
    if (atomic_load(&available)) return;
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
    bg.source_check = (uintptr_t)task + SOURCE_CHECK_RETURN;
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
 * source. Every explicit stop, stale observer, page exit or other owner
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
    if (check && !fpv_page(manager)) {
        s.fpv = false;
        page_since = 0;
    }
    s.permitted = s.permitted && openipc_record_live();
    s.playback = s.playback || openipc_playback_ticket();
    bool retain = find_live_source(&lease, s, check);
    bool released = !retain && lease.owned && lease.manager == s.manager;
    if (!retain) {
        ++stops;
        find_release_to_stock(&lease, s.manager);
    }
    pthread_mutex_unlock(&lock);
    if (released)
        TG_LOG(bg.host, TG_INFO, "OpenIPC Find My Drone handed back periodic=%d fpv=%d age_ms=%llu",
               check, s.fpv, (unsigned long long)(s.now - s.picture));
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
        .permitted = allowed && openipc_record_live(), .openipc = sample.token != 0,
        .fpv = fpv_page(manager), .playback = openipc_playback_ticket() != 0
    };
    if (s.permitted && (observed_viewer != s.viewer || observed_state != state)) {
        observed_viewer = s.viewer;
        observed_state = state;
        TG_LOG(bg.host, TG_INFO, "OpenIPC Find My Drone state=%d fpv=%d source=%d", state, s.fpv, s.stream);
    }
    pthread_mutex_lock(&lock);
    /* The five-way menu leaves FPV while VIDEO0 keeps advancing. A
     * return to FPV starts a new eligibility window on that same stream.
     * An explicit stop on an uninterrupted page still takes precedence. */
    if (!s.fpv) page_since = 0;
    else if (!page_since) page_since = s.picture;
    if (s.since && s.since < page_since) s.since = page_since;
    latest = s;
    enum find_command command = find_step(&lease, s);
    unsigned revision = stops;
    bool retry = lease.retry != 0;
    pthread_mutex_unlock(&lock);
    if (command == FIND_NONE || !manager || manager != *bg.instance) return;
    if (command == FIND_BEGIN && (!openipc_record_live() || !fpv_page(manager) ||
        openipc_playback_ticket() || !picture_recent(s.picture, session_ms()) ||
        bg.state(manager, BG_RECORD) != REC_IDLE)) return;
    int rc = command == FIND_BEGIN ? bg.start(manager) : bg.stop(manager);
    pthread_mutex_lock(&lock);
    /* A synchronous stop during a media request still wins. */
    if (revision == stops) find_ack(&lease, s, command, rc);
    else if (command == FIND_BEGIN) find_ack(&lease, s, command, -1);
    pthread_mutex_unlock(&lock);
    if (!retry || !rc)
        TG_LOG(bg.host, rc ? TG_WARN : TG_INFO, "OpenIPC Find My Drone %s result=%d state=%d",
               command == FIND_BEGIN ? "start" : "stop", rc,
               manager == *bg.instance ? bg.state(manager, BG_RECORD) : REC_UNKNOWN);
}
