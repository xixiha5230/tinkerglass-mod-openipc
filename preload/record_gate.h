/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef OPENIPC_RECORD_GATE_H
#define OPENIPC_RECORD_GATE_H
#include <stdbool.h>
#include <stdint.h>

/* N3 01.00.0900. ID 1 shares the graph and belongs to Find My Drone. */
enum { NORMAL_RECORD = 0, WIRELESS_STREAM = 0, PANEL_STREAM = 1 };
enum rec_state { REC_UNKNOWN, REC_IDLE, REC_STARTING, REC_RUNNING, REC_STOPPING };
enum rec_intent { REC_NONE, REC_BEGIN, REC_END };
enum rec_button { REC_UNAVAILABLE, REC_READY, REC_PENDING, REC_ACTIVE };

struct rec_sample {
    uintptr_t manager;
    int id, stream, state;
    bool media_ok, frames;
};
struct rec_lease {
    uintptr_t manager;
    bool owned, seen_running, finish;
    uint64_t deadline, retry;
};

static inline int rec_target(bool osd, bool clean)
{
    return osd ? PANEL_STREAM : clean ? WIRELESS_STREAM : -1;
}

static inline bool rec_valid_source(int stream)
{
    return stream == PANEL_STREAM || stream == WIRELESS_STREAM;
}

static inline bool rec_available(struct rec_sample s)
{
    return s.manager && s.frames && s.media_ok && s.id == NORMAL_RECORD &&
           rec_valid_source(s.stream);
}

/* No observed recording is ours unless our own start was acknowledged.
 * A signal gap cancels a pending start and latches a stop even if the
 * camera returns before the service leaves STARTING. Never auto-resume. */
static inline enum rec_intent rec_decide(struct rec_lease *l, struct rec_sample s,
                                         enum rec_intent tap, uint64_t now)
{
    if (!l->owned) return tap == REC_BEGIN && rec_available(s) && s.state == REC_IDLE
                              ? REC_BEGIN : REC_NONE;
    if (l->manager != s.manager || s.id != NORMAL_RECORD || s.state == REC_STOPPING ||
        (s.state == REC_IDLE && (l->seen_running || now >= l->deadline))) {
        *l = (struct rec_lease){0};
        return REC_NONE;
    }
    if (!rec_available(s) || tap == REC_END) l->finish = true;
    if (s.state == REC_RUNNING || s.state == REC_STARTING) l->seen_running = true;
    if (l->finish && now >= l->retry &&
        (s.state == REC_RUNNING || (s.state == REC_STARTING && now >= l->deadline)))
        return REC_END;
    return REC_NONE;
}

static inline void rec_ack(struct rec_lease *l, uintptr_t manager, enum rec_intent action, int rc, uint64_t now)
{
    if (action == REC_BEGIN && manager && !rc)
        *l = (struct rec_lease){.manager = manager, .owned = true, .deadline = now + 5000};
    if (action == REC_END && l->owned && manager == l->manager) {
        if (!rc) *l = (struct rec_lease){0};
        else l->retry = now + 750;
    }
}

static inline enum rec_button rec_feedback(const struct rec_lease *l, struct rec_sample s)
{
    if (l->owned) return s.state == REC_RUNNING && !l->finish ? REC_ACTIVE : REC_PENDING;
    return rec_available(s) && s.state == REC_IDLE ? REC_READY : REC_UNAVAILABLE;
}
#endif
