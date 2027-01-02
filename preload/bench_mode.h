/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Compiled into local bench builds only. The SDK wakes one sleeping
 * reader on publication. Only the UI callback touches the receiver. */
#ifndef OPENIPC_BENCH_MODE_H
#define OPENIPC_BENCH_MODE_H
#include "aircraft.h"
#include "recorder.h"
#include "playback.h"

bool openipc_transitioning(void);

static const char *mode_action(const char *command, bool editing)
{
    bool status = !strcmp(command, "status");
    /* Keep this wire token distinct from the exported TG_MOD id. */
    bool enter = !strcmp(command, "enter");
    if (!status && !enter && strcmp(command, "dji")) return "invalid";
    if (openipc_returning()) return "returning";
    if (openipc_playback_active()) return "playback";
    if (openipc_transitioning()) return openipc_selected() ? "starting" : "stopping";
    if (status || enter == openipc_selected()) {
        if (!openipc_selected()) return "dji";
        return openipc_live() ? "live" : "waiting";
    }
    if (editing || openipc_aircraft_busy()) return "busy";
    if (openipc_record_changing()) return "recording";
    if (!enter) return openipc_request_return() ? "returning" : "busy";
    struct openipc_request request;
    switch (request_input(&request)) {
    case OPENIPC_ACCEPTED: return "starting";
    case OPENIPC_NEED_KEY: return "need-key";
    case OPENIPC_WRONG_BAND: return "wrong-band";
    case OPENIPC_BUSY: return "busy";
    default: return "unavailable";
    }
}

#if OPENIPC_BENCH
#include <pthread.h>
#include <semaphore.h>
#include "tg_request.h"
#include "session.h"
#include "tune_guard.h"

#define MODE_DIR TG_PATH_RUN "/openipc/mode"
#define MODE_REQUEST MODE_DIR "/request-"

struct mode_call {
    sem_t done;
    uint64_t posted;
    char command[16];
    const char *result;
};

static void mode_ui(void *arg)
{
    struct mode_call *call = arg;
    bool editing = pending || tune_queued || (candidate.channel && tune_owner == openipc_tune_session());
    call->result = session_ms() - call->posted < 1500 ? mode_action(call->command, editing) : "expired";
    sem_post(&call->done);
}

static void *mode_watch(void *unused)
{
    (void)unused;
    char prefix[128], path[TG_REQUEST_PATH];
    snprintf(prefix, sizeof prefix, MODE_REQUEST "%d-", (int)getpid());
    int watch = tg_request_watch(prefix);
    if (watch < 0) return NULL;
    struct mode_call call;
    if (sem_init(&call.done, 0, 0)) { close(watch); return NULL; }
    tg_request_drop(prefix);
    char owner[32];
    int n = snprintf(owner, sizeof owner, "%d", (int)getpid());
    if (tg_request_put(MODE_DIR "/ready-", "ui", owner, n, path, sizeof path)) goto done;
    for (;;) {
        tg_request_wait(watch, -1);
        char requests[TG_REQUEST_MAX][TG_REQUEST_PATH];
        int count = tg_request_list(prefix, requests, TG_REQUEST_MAX);
        for (int i = 0; i < count; ++i) {
            const char *file = requests[i], *tag = file + strlen(prefix);
            struct stat s;
            if (strlen(tag) != 16 || strspn(tag, "0123456789abcdef") != 16 ||
                lstat(file, &s) || !S_ISREG(s.st_mode) || s.st_uid != geteuid() ||
                s.st_nlink != 1 || (s.st_mode & 0777) != 0600) continue;
            long size = tg_request_take(file, call.command, sizeof call.command);
            if (size < 0 || size != s.st_size || size != (long)strlen(call.command)) continue;
            const char *reply = "expired";
            time_t age = time(NULL) - s.st_mtime;
            if (age >= 0 && age <= 2) {
                reply = "busy";
                call.posted = session_ms();
                if ((!strcmp(call.command, "status") || !tune_editing(TG_PATH_RUN "/" TG_FILE_POPUP_LOCK)) &&
                    !display->ui_post(mode_ui, &call)) {
                    while (sem_wait(&call.done) != 0) {
                        if (errno != EINTR) goto done;
                    }
                    reply = call.result;
                }
            }
            tg_request_put(MODE_DIR "/reply-", tag, reply, strlen(reply), path, sizeof path);
        }
    }
done:
    sem_destroy(&call.done);
    close(watch);
    return NULL;
}

static void start_mode_control(void)
{
    struct stat s;
    if ((mkdir(MODE_DIR, 0700) && errno != EEXIST) || lstat(MODE_DIR, &s) ||
        !S_ISDIR(s.st_mode) || s.st_uid != geteuid() || (s.st_mode & 0777) != 0700) return;
    tg_request_drop(MODE_DIR "/ready-");
    pthread_t thread;
    if (!pthread_create(&thread, NULL, mode_watch, NULL)) pthread_detach(thread);
}
#endif
#endif
