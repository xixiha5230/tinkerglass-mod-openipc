/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <assert.h>
#include "playback.h"

int main(void)
{
    struct playback_gate gate = {0};
    uint64_t t = UINT32_MAX - 800u;
    assert(playback_step(gate, 0, true, t) == PB_WAIT);
    playback_move(&gate, PB_OPENING, t);
    uint64_t first = gate.ticket;
    assert(playback_step(gate, 0, true, t+500) == PB_WAIT);
    assert(playback_step(gate, first, false, t+500) == PB_BACK);
    assert(playback_step(gate, first, true, t+12000) == PB_BACK);
    assert(playback_step(gate, first, true, t+600) == PB_ENTER);
    playback_move(&gate, PB_REPLAY, t+600);
    assert(playback_step(gate, first, true, t+86400000) == PB_WAIT);
    assert(playback_step(gate, 0, false, t+900) == PB_BACK);
    playback_move(&gate, PB_RETURN, t+900);
    assert(playback_step(gate, gate.ticket, false, t+1000) == PB_WAIT);
    assert(playback_step(gate, first, false, t+1500) == PB_WAIT);
    assert(playback_step(gate, gate.ticket, false, t+1500) == PB_RESUME);
    playback_move(&gate, PB_LIVE, t+1500);
    playback_move(&gate, PB_OPENING, t+1600);
    assert(playback_step(gate, first, true, t+2000) == PB_WAIT);
    assert(playback_step(gate, gate.ticket, true, t+2000) == PB_ENTER);
    return 0;
}
