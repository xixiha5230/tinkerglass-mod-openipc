/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef OPENIPC_FIND_GATE_H
#define OPENIPC_FIND_GATE_H

#include "meter.h"
#include "video_link.h"
#include "record_gate.h"

/* The observer and the native background task share this lease.
 * A short or stale run must not replace the previous rescue clip. */
enum { FIND_STABLE_MS = 2000, FIND_START_MS = 5000, FIND_STOP_RETRY_MS = 500 };
enum find_command { FIND_NONE, FIND_BEGIN, FIND_END };
struct find_input {
    uintptr_t manager;
    uint64_t viewer, since, picture, now;
    int state, stream;
    bool permitted, live, playback, clean;
};

/* Admission counts new video only, regardless of the active EW page. */
struct find_window {
    uintptr_t manager;
    uint64_t viewer, run, first, last;
    int stream;
};
struct find_lease {
    struct find_window window;
    uintptr_t manager;
    uint64_t viewer, since, issued, retry;
    int stream;
    bool owned, busy, ending;
};

/* The panel also advances when only the UI redraws. Qualify and end
 * the clip using the viewer's VIDEO0 timestamps, independent of menus. */
static inline bool find_attached(struct find_input s)
{
    return s.permitted && !s.playback && s.manager && s.viewer && s.clean &&
           rec_valid_source(s.stream) && s.since >= s.viewer && s.picture >= s.since &&
           s.now >= s.picture && s.now - s.picture < VIDEO_GAP_MS;
}

static inline bool find_receiving(struct find_input s)
{
    return find_attached(s) && s.live && picture_recent(s.picture, s.now);
}

static inline bool find_admit(struct find_window *w, struct find_input s)
{
    if (!find_receiving(s) || s.state != REC_IDLE) {
        *w = (struct find_window){0};
        return false;
    }
    if (w->viewer != s.viewer || w->run != s.since || w->manager != s.manager ||
        w->stream != s.stream || s.now < w->last || s.now - w->last >= PICTURE_GAP_MS)
        *w = (struct find_window){s.manager, s.viewer, s.since, s.now, s.now, s.stream};
    w->last = s.now;
    return s.picture >= w->first && s.picture - w->first >= FIND_STABLE_MS;
}

static inline bool find_same_run(const struct find_lease *l, struct find_input s)
{
    return s.viewer == l->viewer && s.since == l->since;
}

/* Only a periodic check of the exact recording started on our behalf
 * can use the OpenIPC source. A normal stop command always wins. Check
 * the live frame timestamp here too, in case the observer has stalled. */
static inline bool find_live_source(const struct find_lease *l, struct find_input s,
                                    bool periodic)
{
    return periodic && l->owned && !l->ending && l->manager == s.manager &&
           s.state == REC_RUNNING && l->viewer == s.viewer && l->stream == s.stream && find_attached(s);
}

/* The stock task or the wearer is stopping this recorder. Relinquish
 * it before the stop, even if ID 1 is immediately reused and no observer
 * ever sees IDLE. Stock owns any retry. Keep the no-restart marker. */
static inline void find_release_to_stock(struct find_lease *l, uintptr_t manager)
{
    if (!manager) return;
    if (l->window.manager == manager) l->window = (struct find_window){0};
    if (l->manager == manager) {
        l->ending = true;
        l->owned = false;
    }
}

static inline enum find_command find_step(struct find_lease *l, struct find_input s)
{
    if (!l->owned) {
        if (find_same_run(l, s)) {
            l->window = (struct find_window){0};
            return FIND_NONE;
        }
        return find_admit(&l->window, s) ? FIND_BEGIN : FIND_NONE;
    }
    if (s.manager != l->manager || s.state == REC_STOPPING ||
        (s.state == REC_IDLE && (l->busy || s.now - l->issued >= FIND_START_MS))) {
        l->owned = false;
        return FIND_NONE;
    }
    if (s.state == REC_RUNNING || s.state == REC_STARTING) l->busy = true;
    /* Brief frame gaps can span several samples without a link loss.
     * Latch a confirmed loss, even if STARTING has not completed. */
    if (l->viewer != s.viewer || l->stream != s.stream || !find_attached(s) || s.state == REC_UNKNOWN)
        l->ending = true;
    if (!l->ending) l->since = s.since;
    if (!l->ending || s.now < l->retry) return FIND_NONE;
    return s.state == REC_RUNNING ||
           (s.state == REC_STARTING && s.now - l->issued >= FIND_START_MS) ? FIND_END : FIND_NONE;
}

static inline void find_ack(struct find_lease *l, struct find_input s,
                            enum find_command command, int result)
{
    if (command == FIND_BEGIN) {
        /* A rejected request or an explicit stop must never turn into
         * repeated start attempts on the same uninterrupted frame run. */
        *l = (struct find_lease){
            .manager=s.manager, .viewer=s.viewer, .since=s.since, .stream=s.stream,
            .issued=s.now, .owned=result == 0
        };
    } else if (command == FIND_END && l->owned && s.manager == l->manager) {
        l->ending = true;
        if (result == 0) l->owned = false;
        else l->retry = s.now + FIND_STOP_RETRY_MS;
    }
}
#endif
