/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef OPENIPC_FIND_H
#define OPENIPC_FIND_H
#include "meter.h"
#include "tg.h"

/* One menu instance, one session observer. The DJI background task can
 * independently stop or replace its recording at any time. */
void openipc_find_prepare(const tg_host *host);
void openipc_find_step(struct meter_sample sample, bool allowed);
bool openipc_find_owned(void);
#endif
