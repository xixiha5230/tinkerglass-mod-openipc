/* SPDX-License-Identifier: AGPL-3.0-or-later */
#define _GNU_SOURCE
#include <assert.h>
#include "meter.h"
#include "quality.h"
#include "wfb_meter.h"

int main(void)
{
    struct meter_window w = {0};
    const uint64_t base = UINT32_MAX - 500u;
    assert(!meter_count(&w, base, base));
    assert(!meter_count(&w, base + 400, base + 300000));
    assert(!meter_count(&w, base + 800, base + 600000));
    assert(meter_count(&w, base + 1000, base + 750000) == 6000);
    assert(!meter_count(&w, base + 1550, base + 820000));
    assert(!meter_count(&w, base + 2050, base + 950000));
    assert(meter_count(&w, base + 2550, base + 1070000) == 2000);
    assert(!meter_count(&w, base + 2650, 100));
    assert(!meter_count(&w, base + 3150, UINT64_MAX - 50));
    assert(!meter_count(&w, base + 3650, UINT64_MAX));
    struct meter_sample s = {base, base + 1200, 5500, 0, 0, base + 100};
    struct meter_sample scan = {0};
    struct picture_run run = {0};
    assert(meter_advance(&scan, base, base + 100));
    assert(!picture_progress(&run, scan, base, base + 100)); /* first advance */
    assert(!meter_advance(&scan, base, base + 300));
    assert(picture_progress(&run, scan, base, base + 301)); /* before first bitrate sample */
    assert(picture_progress(&run, scan, base, base + 699));
    assert(!picture_progress(&run, scan, base, base + 700)); /* expiry */
    assert(meter_advance(&scan, base, base + 800));
    assert(!meter_advance(&scan, base, base + 1000));
    assert(picture_progress(&run, scan, base, base + 1030));
    assert(meter_advance(&scan, base, base + 1400));
    assert(!meter_advance(&scan, base, base + 1550));
    assert(!picture_progress(&run, scan, base, base + 1551)); /* missed the whole outage */
    assert(picture_progress(&run, scan, base, base + 1650));
    assert(!picture_progress(&run, scan, base + 1, base + 1750));
    scan.since = scan.at + 1;
    assert(!picture_progress(&run, scan, base, base + 1750));
    assert(meter_value(s, base, base + 1722) == 5500);
    assert(!meter_value(s, base + 1, base + 1722));
    assert(!meter_value(s, base, base + 1150));
    assert(!meter_value(s, base, base + 4000));
    s.quality = 101;
    assert(!meter_value(s, base, base + 1722));
    s.quality = 100;
    assert(meter_value(s, base, base + 1722) == 5500);
    s.kbps = METER_MAX_KBPS + 1;
    assert(!meter_value(s, base, base + 1722));
    struct n3_wfb_meter counter = {0};
    n3_wfb_update(&counter, UINT32_MAX - 30, UINT32_MAX - 4);
    uint64_t old = counter.snapshot;
    n3_wfb_update(&counter, 69, 0);
#if OPENIPC_DEBUG
    n3_wfb_totals(&counter, UINT32_MAX - 30, UINT32_MAX - 4, UINT32_MAX, 0, 20, 3, 2);
    n3_wfb_totals(&counter, 69, 0, 3, 1, 25, 4, 3);
    assert(counter.fragments == (UINT64_C(1) << 32) + 69);
    assert(counter.missing == (UINT64_C(1) << 32));
    assert(counter.repaired == (UINT64_C(1) << 32) + 3);
    assert(counter.unrepaired == 1 && counter.rtp == 25 && counter.lost == 4 && counter.gaps == 3);
#else
    _Static_assert(sizeof counter == sizeof counter.snapshot, "release OSD only");
#endif
    assert(openipc_quality(old, counter.snapshot) == 55);
    assert(openipc_quality(0, n3_wfb_pack(700,0)) == 100);
    assert(openipc_quality(0, n3_wfb_pack(700,7)) == 80);
    assert(openipc_quality(0, n3_wfb_pack(700,140)) == 20);
    assert(openipc_quality(0, n3_wfb_pack(700,700)) == 1);
    assert(!openipc_quality(old, old));
    assert(!openipc_quality(0,n3_wfb_pack(5,0)));
    assert(!openipc_quality(0,n3_wfb_pack(50,51)));
    assert(!openipc_quality(n3_wfb_pack(1000,42), n3_wfb_pack(900,50)));
    return 0;
}
