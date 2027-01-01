/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef OPENIPC_PLAYBACK_H
#define OPENIPC_PLAYBACK_H
#include <stdbool.h>
#include <stdint.h>

/* The low bits describe the owner. The remaining bits identify the
 * particular transition, so an old VIDEO0 observation cannot start a
 * dismissed page or release a newer one. */
enum playback_phase { PB_LIVE, PB_OPENING, PB_REPLAY, PB_RETURN };
enum playback_action { PB_WAIT, PB_ENTER, PB_BACK, PB_RESUME };
struct playback_gate { uint64_t ticket, since; };

static inline enum playback_phase playback_phase(struct playback_gate gate)
{
    return (enum playback_phase)(gate.ticket & 3);
}

static inline void playback_move(struct playback_gate *gate, enum playback_phase phase, uint64_t now)
{
    gate->ticket = ((gate->ticket & ~(uint64_t)3) + 4) | phase;
    gate->since = now;
}

static inline enum playback_action playback_step(struct playback_gate gate, uint64_t released,
                                                  bool attached, uint64_t now)
{
    enum playback_phase phase = playback_phase(gate);
    if (phase == PB_LIVE) return PB_WAIT;
    if (phase == PB_RETURN)
        return released == gate.ticket && now - gate.since >= 250 ? PB_RESUME : PB_WAIT;
    if (!attached) return PB_BACK;
    if (phase == PB_REPLAY) return PB_WAIT; /* no duration limit */
    if (now - gate.since >= 12000) return PB_BACK;
    return released == gate.ticket ? PB_ENTER : PB_WAIT;
}

/* UI thread. The stock page already owns its own file selection. */
bool openipc_playback_active(void);
void openipc_playback_reset(void);
void openipc_playback_preempt(void);
bool openipc_playback_update(uint64_t released);
/* Session observer. Never dereference EW objects here. */
uint64_t openipc_playback_ticket(void);
#endif
