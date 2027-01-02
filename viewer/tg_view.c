/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Tinkerglass core.display on N3. Keep per-pixel blending and all keys in
 * the stock UI. No DJI connection flags, aircraft settings or input grabs. */
#include "tg_view.h"
#include "display_guard.h"
#include "display_edge.h"
#include <poll.h>
#include <sys/stat.h>
#include <time.h>
#include <stdlib.h>

#include "tg_contract.h"
#define N3_TG_RUN TG_PATH_RUN
static uint64_t tick_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

static bool line(const char *path, char *buf, size_t n)
{
    FILE *f = fopen(path, "r");
    if (!f) return false;
    bool ok = fgets(buf, (int)n, f) && strchr(buf, '\n') && fgetc(f) == EOF && !ferror(f);
    fclose(f);
    return ok;
}

bool tg_menu_healthy(int pid)
{
    char session[320], health[160], ui[48];
    int owner, loaded, expected;
    snprintf(ui, sizeof ui, " ui=%d ", pid);
    return pid > 1 && line(N3_TG_RUN "/session", session, sizeof session) &&
           strstr(session, ui) && strstr(session, " healthy=1 ") &&
           line(N3_TG_RUN "/health", health, sizeof health) &&
           sscanf(health, "pid=%d loaded=%d expected=%d ", &owner, &loaded, &expected) == 3 &&
           owner == pid && loaded > 0 && loaded == expected;
}

static bool renderer_ok(struct tg_view *v)
{
    struct owners owners;
    return read_display_owners(&owners) && owners.menu == v->menu &&
           owners.video == v->renderer && tg_menu_healthy(v->menu);
}

/* Bracket one configuration interrupt on the existing monitor thread.
 * Limit each attempt to about one refresh. Keep all file I/O and lock
 * acquisition for phase tracking off the decoder and receiver threads. */
static void probe_display(struct tg_view *v, struct display_probe *p, uint64_t ms)
{
    if (!p->left) {
        if (ms < p->next_ms) return;
        p->left = 21;
        p->begin_us = 0;
        p->next_ms = ms + 1500;
    }
    --p->left;
    int lock = diagnostic_lock();
    if (lock < 0) {
        if (lock != -2) p->left = 0;
        return;
    }
    uint64_t begin = tick_us();
    uint32_t count;
    FILE *f = fopen("/proc/display/irq", "re");
    bool valid = f && display_config_count(f, &count);
    uint64_t end = tick_us();
    if (f) fclose(f);
    close(lock);
    if (!valid) {
        p->left = 0;
        return;
    }
    uint64_t edge = display_probe_update(p, begin, end, count);
    if (edge) {
        atomic_store_explicit(&v->latch_us, edge, memory_order_relaxed);
        p->left = 0;
        p->next_ms = ms + 6000;
    }
}

static void *monitor(void *arg)
{
    struct tg_view *v = arg;
    struct video_link link = {0};
    struct display_probe probe = {0};
    bool reported = false, ok = true;
    while (ok) {
        struct pollfd event = {v->pipefd[0], POLLIN, 0};
        int rc = poll(&event, 1, probe.left ? 1 : 50);
        if (rc < 0 && errno == EINTR) continue;
        if (rc < 0 || (event.revents & (POLLERR | POLLNVAL))) {
            ok = false;
            break;
        }
        if (event.revents & POLLHUP) break;
        uint64_t now = tick_us() / 1000;
        bool ready = video_expire(&link, now);
        if (event.revents & POLLIN) {
            struct video_progress item;
            if (read(event.fd, &item, sizeof item) != sizeof item ||
                item.renderer != (uint32_t)v->renderer) {
                ok = false;
                break;
            }
            ready = video_observe(&link, item, now);
        }
        if (ready && reported) probe_display(v, &probe, now);
        if (reported == ready) continue;
        if (!ready) {
            probe = (struct display_probe){0};
            atomic_store_explicit(&v->latch_us, 0, memory_order_relaxed);
        }
        if ((ready && !renderer_ok(v)) || !v->notify || !v->notify(ready)) {
            ok = false;
            break;
        }
        reported = ready;
    }
    if (reported && !v->notify(false)) ok = false;
    if (!ok) atomic_store(&v->failed, true);
    return NULL;
}

bool tg_view_start(struct tg_view *v, int menu)
{
    v->menu = menu;
    v->renderer = getpid();
    atomic_init(&v->failed, false);
    atomic_init(&v->latch_us, 0);
    if (!tg_menu_healthy(menu) || pipe(v->pipefd)) return false;
    if (fcntl(v->pipefd[1], F_SETFL, O_NONBLOCK) ||
        pthread_create(&v->worker, NULL, monitor, v)) {
        close(v->pipefd[0]);
        close(v->pipefd[1]);
        return false;
    }
    return true;
}

bool tg_view_sample(struct tg_view *v, struct video_progress progress)
{
    return !atomic_load(&v->failed) &&
           write(v->pipefd[1], &progress, sizeof progress) == sizeof progress;
}

void tg_view_stop(struct tg_view *v)
{
    close(v->pipefd[1]);
    pthread_join(v->worker, NULL);
    close(v->pipefd[0]);
}
