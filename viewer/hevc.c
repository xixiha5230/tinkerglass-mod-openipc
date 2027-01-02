/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Feed complete HEVC access units to the stock VC8000D decoder.
 * The stock splitter feeds the display and a separate clean video
 * output. No rendered menus or scanout buffers enter the latter.
 * The Tinkerglass UI owns its graphics plane throughout the session. */
#include "n3_live_au.h"
#include "omx_graph.h"
#include "display_guard.h"
#include "video_link.h"
#include "tg_view.h"
#include "frame_clock.h"
#include "report.h"
#include "timing.h"
extern void openipc_measure(uint64_t ms, uint64_t bytes, bool clean);
#include <sys/stat.h>
#include <dlfcn.h>
#include <inttypes.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/system_properties.h>
#include <time.h>
#include <unistd.h>

struct client {
    struct omx_graph graph;
    struct tg_view view;
    struct scanout first_scan, last_scan;
    bool scanned;
    uint64_t sent, sent_bytes, next_sample;
    int menu, video;
    struct frame_clock clock;
    nir_live_t *input;
#if OPENIPC_DEBUG
    struct timing_histogram queue, pacing, submission;
    uint64_t previous, slow;
#endif
};
static volatile sig_atomic_t cancel;

static bool running(const char *property)
{
    char value[PROP_VALUE_MAX];
    return __system_property_get(property, value) > 0 && !strcmp(value, "running");
}

static bool unchanged(struct client *c)
{
    if (!running("init.svc.dji_media_server")) return false;
    if (!c->graph.releasing && !running("init.svc.dji_sdrs_agent")) {
        /* A running stock SDR agent and a live internal OpenIPC receiver
         * are exclusive. Bind the alternative to this exact viewer. */
        extern bool openipc_radio_bound(int, bool *);
        bool handoff = false;
        if (!openipc_radio_bound(c->menu, &handoff)) {
            if (handoff) {
                c->graph.reason = "selection";
                cancel = 1;
            }
            return false;
        }
    }
    struct owners p;
    bool ok = read_display_owners(&p) && permitted(p, c->menu, c->graph.node[DISPLAY] ? getpid() : 0);
    if (!ok) {
        printf("NATIVE_GUARD video=%d menu=%d self=%d\n", p.video, p.menu, getpid());
        return false;
    }
    if (!tg_menu_healthy(p.menu)) return false;
    c->menu = p.menu;
    c->video = p.video;
    return true;
}

static bool graph_guard(void *context, bool require_vacant)
{
    struct client *c = context;
    return !cancel && unchanged(c) && (!require_vacant || !c->video);
}

static bool sample(struct client *c)
{
    if (!unchanged(c)) return false;
    if (c->video != getpid()) return !c->scanned;
    FILE *f = fopen("/proc/display/plane", "re");
    if (!f) return false;
    struct scanout s = {0};
    bool active = video_counters(f, &s);
    fclose(f);
    if (active) {
        uint32_t advanced = s.frames - c->last_scan.frames;
        if (c->scanned && advanced && advanced < UINT32_C(0x80000000))
            openipc_measure(now_us() / 1000, c->sent_bytes, c->graph.clean);
        if (c->scanned)
            frame_clock_feedback(&c->clock, advanced, s.drops - c->last_scan.drops);
        else
            c->first_scan = s;
        c->scanned = true;
        c->last_scan = s;
        struct video_progress item = {now_us() / 1000, s.frames, (uint32_t)getpid()};
        return tg_view_sample(&c->view, item);
    }
    return true;
}

static bool hal_init(void)
{
    struct dev { const char *name; void *attach, *detach, *data; };
    static struct dev devices[4];
    void *hal = dlopen("libduml_hal.so", RTLD_NOW | RTLD_GLOBAL);
    void *codec = dlopen("libduml_vcodec.so", RTLD_NOW | RTLD_GLOBAL);
    if (!hal || !codec) return false;
    int (*init)(struct dev *) = dlsym(hal, "duss_hal_initialize");
    devices[0] = (struct dev){"/dev/vdec0", dlsym(codec, "duss_hal_attach_vdec"),
                              dlsym(codec, "duss_hal_detach_vdec"), NULL};
    devices[1] = (struct dev){"/dev/ion0", dlsym(hal, "duss_hal_attach_ion_mem"),
                              dlsym(hal, "duss_hal_detach_ion_mem"), NULL};
    devices[2] = (struct dev){"/dev/dji_display", dlsym(hal, "duss_hal_attach_disp"),
                              dlsym(hal, "duss_hal_detach_disp"), NULL};
    if (!devices[2].attach || !devices[2].detach) return false;
    return init && devices[0].attach && devices[0].detach && devices[1].attach &&
           devices[1].detach && !init(devices);
}

static bool submit(struct client *c, const uint8_t *data, unsigned size, OMX_U32 flags)
{
    uint64_t end = now_us() + 450000;
    while (!atomic_load(&c->graph.error) && !cancel && now_us() < end) {
        OMX_BUFFERHEADERTYPE *b = omx_graph_take(&c->graph);
        if (!b) { usleep(1000); continue; }
        if (!b->pBuffer || size > b->nAllocLen) return false;
        if (size) memcpy(b->pBuffer, data, size);
        b->nOffset = 0;
        b->nFlags = flags;
        b->nFilledLen = size;
        b->nTimeStamp = (OMX_TICKS)c->sent * 1000000 / 60;
        return !c->graph.api.EmptyThisBuffer(c->graph.node[DECODER], b);
    }
    return false;
}

static int picture(void *context, const uint8_t *data, uint32_t size)
{
    struct client *c = context;
    if (cancel) return -1;
#if OPENIPC_DEBUG
    uint64_t start = timing_us();
#endif

    /* Avoid reading display diagnostics at camera rate after startup. */
    if (!c->scanned || now_us() >= c->next_sample) {
        int fd = diagnostic_lock();
        /* Retry briefly if the launcher is reading the first frame. */
        if (fd == -2 && !c->scanned) {
            usleep(1000);
            fd = diagnostic_lock();
        }
        if (fd == -2) {
            /* Allow temporary contention with other display readers. */
            if (!c->scanned || now_us() - c->next_sample >= 2000000u) {
                c->graph.reason = "diagnostic-busy";
                return -1;
            }
        } else {
            if (fd < 0) { c->graph.reason = "diagnostic-open"; return -1; }
            bool ok = sample(c);
            close(fd);
            if (!ok) {
                if (!c->graph.reason) c->graph.reason = "sample";
                return -1;
            }
            c->next_sample = now_us() + 100000;
        }
    }
    unsigned config = nir_hevc_config_bytes(data, size);
    if (!config || config >= size) { c->graph.reason = "format"; return -1; }
    uint64_t prepared = now_us();
    uint64_t edge = atomic_load_explicit(&c->view.latch_us, memory_order_relaxed);
    uint64_t due = phase_due(&c->clock, prepared, c->input->queued_after, edge);
    if (due > prepared) {
        struct timespec wake = {(time_t)(due / 1000000), (long)(due % 1000000) * 1000};
        while (!cancel && clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &wake, NULL) == EINTR) {}
    }
    if (!submit(c, data, size, OMX_BUFFERFLAG_ENDOFFRAME)) {
        c->graph.reason = cancel ? "cancel" : "submit";
        return -1;
    }
    c->clock.submitted = now_us();
#if OPENIPC_DEBUG
    uint64_t end = c->clock.submitted, queued = c->input->queued_at_us;
    if (queued && start >= queued && end >= start) {
        timing_add(&c->queue, start - queued);
        timing_add(&c->pacing, due - prepared);
        timing_add(&c->submission, end - queued);
        if (c->previous && end > c->previous + 25000) ++c->slow;
        c->previous = end;
    }
#endif
    ++c->sent;
    c->sent_bytes += size;
    return 0;
}

static bool finish(struct client *c)
{
    uint64_t end = now_us() + 120000;
    while (now_us() < end && !cancel && !atomic_load(&c->graph.error)) {
        if (!sample(c)) return false;
        usleep(5000);
    }
    if (cancel || !submit(c, NULL, 0, OMX_BUFFERFLAG_EOS)) return false;
    end = now_us() + 800000;
    while (!cancel && !atomic_load(&c->graph.eos) && now_us() < end && !atomic_load(&c->graph.error)) {
        if (!sample(c)) return false;
        usleep(5000);
    }
    /* EOS can precede the final output callback. */
    usleep(40000);
    if (cancel || !c->sent || !sample(c) || atomic_load(&c->graph.error) ||
        !atomic_load(&c->graph.eos) || atomic_load(&c->graph.returned) < c->sent) return false;
    return c->scanned && c->video == getpid() && c->last_scan.frames != c->first_scan.frames;
}

static void stopped(int sig) { (void)sig; cancel = 1; }

int n3_play_stream(int fd, int menu, bool (*notify)(bool))
{
    static struct client c;
    static uint8_t data[MAX_AU];
    nir_live_t input;
    c.input = &input;
    c.menu = menu;
    c.view.notify = notify;
    char fw[PROP_VALUE_MAX];
    if (!__system_property_get("dji.prop.external_version", fw) ||
        (strcmp(fw, "01.00.09.00") && strcmp(fw, "01.00.0900"))) return 64;
    alarm(12); /* Bound setup even if a vendor call blocks. */
    signal(SIGINT, stopped);
    signal(SIGTERM, stopped);
    setvbuf(stdout, NULL, _IONBF, 0);
    char model[PROP_VALUE_MAX];
    if (__system_property_get("ro.product.device", model) <= 0 || strcmp(model, "e3t_zv300") ||
        !unchanged(&c)) return 2;
    int rc = nir_live_prime(&input, fd, data, sizeof data, &cancel, 6500, 5000);
    if (rc || !unchanged(&c)) return 2;
    input.end_ms = INT64_MAX;
    input.record_ms = INT32_MAX;
    /* Drain WFB during setup and renderer backpressure. The bounded
     * reader can only skip ahead to a verified random access frame. */
    if (nir_live_prefetch(&input)) return 2;
    if (!hal_init() || pc_omx_api_load(&c.graph.api) || c.graph.api.Init()) {
        if (input.queue) nir_live_drain(&input, NULL, NULL);
        return 3;
    }
    int result = 5;
    c.graph.guard = graph_guard;
    c.graph.context = &c;
    bool opened = omx_graph_open(&c.graph);
    if (opened && c.graph.clean) {
        /* The media client's callback threads can outlive FreeHandle.
         * Keep its already-loaded code mapped for this viewer's lifetime.
         * The graph still returns every buffer and component normally. */
        void *sender = dlopen("libOmxMdcSenderSink.so", RTLD_NOLOAD | RTLD_NOW | RTLD_NODELETE);
        if (sender) dlclose(sender);
    }
    if (opened && tg_view_start(&c.view, c.menu)) {
        alarm(0); /* Signal loss is allowed for the duration of the selection. */
        rc = nir_live_drain(&input, picture, &c);
        alarm(8);
        /* Scanout progress proves buffer delivery only. Visibility also
         * depends on the UI layer controlled by the preload module. */
        if (!rc && finish(&c)) result = 0;
        if (cancel && c.scanned && c.video == getpid() &&
            c.last_scan.frames != c.first_scan.frames && !atomic_load(&c.graph.error))
            result = 0;
        tg_view_stop(&c.view);
        if (atomic_load(&c.view.failed)) result = 6;
    }
    if (input.queue) nir_live_drain(&input, NULL, NULL);
    /* The receiver path can already be returning to DJI when a user leaves.
     * From here on the only HAL operations are to release our handles.
     * UI, MEDIA and display state are still checked after deinit. */
    if (!omx_graph_close(&c.graph)) {
        if (!c.graph.reason) c.graph.reason = "idle";
        result = 6;
    }
    if (c.graph.api.Deinit()) { puts("NATIVE_CLOSE deinit"); result = 6; }
    c.graph.releasing = true;
    if (!unchanged(&c)) { c.graph.reason = "final-owner"; result = 6; }
#if OPENIPC_DEBUG
    openipc_summary(AT_FDCWD, "timing.report",
                    "viewer=%d samples=%" PRIu64 " queue_p50_us=%" PRIu64 " queue_p95_us=%" PRIu64
                    " pacing_p50_us=%" PRIu64 " pacing_p95_us=%" PRIu64
                    " submit_p50_us=%" PRIu64 " submit_p95_us=%" PRIu64
                    " submit_max_us=%" PRIu64 " gaps_gt25ms=%" PRIu64 "\n",
                    getpid(), c.submission.count,
                    timing_percentile(&c.queue, 50), timing_percentile(&c.queue, 95),
                    timing_percentile(&c.pacing, 50), timing_percentile(&c.pacing, 95),
                    timing_percentile(&c.submission, 50), timing_percentile(&c.submission, 95),
                    c.submission.peak, c.slow);
    openipc_summary(AT_FDCWD, "video.report",
                    "viewer=%d rc=%d au=%u sent=%" PRIu64 " trimmed=%u peak=%u peak_bytes=%u"
                    " frames=%u dropped=%u error=%x input=%d cancel=%d reason=%s"
                    " clean=%d fallback=%s blocked=%x fault=%u/%x hevc_bytes=%" PRIu64 " resets=%" PRIu64 " catchup=%" PRIu64 " hold_us=%" PRIu64 "\n",
                    getpid(), result, input.records, c.sent, input.trimmed,
                    input.peak_records, input.peak_bytes,
                    (uint32_t)(c.last_scan.frames - c.first_scan.frames),
                    (uint32_t)(c.last_scan.drops - c.first_scan.drops), atomic_load(&c.graph.error),
                    rc, (int)cancel, c.graph.reason ? c.graph.reason : "none",
                    c.graph.clean, c.graph.fallback ? c.graph.fallback : "none", c.graph.blocked,
                    c.graph.fallback_node, c.graph.fallback_error, c.sent_bytes, c.clock.resets, c.clock.catchup, c.clock.max_hold);
#endif
    return result;
}
