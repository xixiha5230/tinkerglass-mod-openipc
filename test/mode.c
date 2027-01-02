/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <assert.h>
#include <string.h>
#include "../preload/aircraft.h"

static bool selected, live, busy, recording, playback, changing, leaving;
static int enters, exits;
static enum openipc_result response;
static enum openipc_result request_input(struct openipc_request *r)
{
    (void)r;
    ++enters;
    return response;
}

#define OPENIPC_BENCH 0
#include "../preload/bench_mode.h"

bool openipc_selected(void) { return selected; }
bool openipc_live(void) { return live; }
bool openipc_aircraft_busy(void) { return busy; }
bool openipc_playback_active(void) { return playback; }
bool openipc_record_changing(void) { return recording; }
bool openipc_returning(void) { return leaving; }
bool openipc_transitioning(void) { return changing; }
bool openipc_request_return(void) { ++exits; return leaving = true; }

#define EXPECT(command, result) assert(!strcmp(mode_action(command, false), result))
int main(void)
{
    EXPECT("status", "dji");
    EXPECT("dji", "dji");
    EXPECT("toggle", "invalid");
    busy = true;
    EXPECT("enter", "busy");
    busy = false;
    assert(!strcmp(mode_action("enter", true), "busy"));
    assert(!enters && !exits);
    response = OPENIPC_NEED_KEY;
    EXPECT("enter", "need-key");
    response = OPENIPC_ACCEPTED;
    EXPECT("enter", "starting");
    changing = selected = true;
    EXPECT("dji", "starting");
    changing = false;
    EXPECT("enter", "waiting");
    live = true;
    EXPECT("enter", "live");
    EXPECT("status", "live");
    recording = true;
    EXPECT("dji", "recording");
    recording = false;
    playback = true;
    EXPECT("dji", "playback");
    playback = false;
    busy = true;
    EXPECT("dji", "busy");
    busy = false;
    assert(enters == 2 && !exits);
    EXPECT("dji", "returning");
    EXPECT("dji", "returning");
    EXPECT("enter", "returning");
    leaving = selected = false;
    changing = true;
    EXPECT("enter", "stopping");
    changing = false;
    EXPECT("status", "dji");
    assert(enters == 2 && exits == 1);
}
