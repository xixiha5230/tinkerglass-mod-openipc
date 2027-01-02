/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef OPENIPC_RECORDER_H
#define OPENIPC_RECORDER_H
#include <stdbool.h>
#include <stdint.h>
#include "tg.h"

/* EW owns its objects. Only the observer issues media service requests. */
void openipc_record_prepare(const tg_host *host);
void openipc_record_video(bool live);
void openipc_record_route(uint64_t viewer, bool fresh, int target);
void openipc_record_step(uint64_t picture, uint64_t since);
bool openipc_record_live(void);
int openipc_record_source(void);
bool openipc_record_idle(void);
bool openipc_record_released(void);
bool openipc_record_changing(void);
void openipc_record_end(void);
#endif
