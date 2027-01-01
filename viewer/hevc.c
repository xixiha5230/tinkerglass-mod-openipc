/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Feed complete HEVC access units to the stock VC8000D decoder. Its
 * output goes directly to the native renderer while VIDEO0 is free.
 * The Tinkerglass UI owns its graphics plane throughout the session. */
#include "n3_live_au.h"
#include "pc_omx.h"
#include "display_guard.h"
#include "video_link.h"
#include "tg_view.h"
#include "frame_clock.h"
#include "report.h"
extern void openipc_measure(uint64_t ms, uint64_t bytes);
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

enum { MAX_SLOTS = 16, MAX_AU = 1024 * 1024 };
_Static_assert(sizeof(OMX_U32) == 4 && sizeof(OMX_TICKS) == 8, "OMX IL ABI");

struct slots {
    OMX_BUFFERHEADERTYPE *buf[MAX_SLOTS];
    unsigned count;
    atomic_uint free;
};
struct client {
    pc_omx_api_t api;
    OMX_HANDLETYPE dec, sink;
    atomic_uint sink_state;
    struct tg_view view;
    struct scanout first_scan, last_scan;
    bool scanned;
    struct slots in, sub;
    atomic_uint error, state, eos;
    atomic_uint_fast64_t returned;
    uint64_t sent;
    uint64_t sent_bytes;
    uint64_t next_sample;
    int menu, video;
    bool releasing;
    const char *reason;
    struct frame_clock clock;
    nir_live_t *input;
};
static volatile sig_atomic_t cancel;

static uint64_t now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static bool running(const char *property)
{
    char value[PROP_VALUE_MAX];
    return __system_property_get(property, value) > 0 && !strcmp(value, "running");
}

static bool unchanged(struct client *c)
{
    if (!running("init.svc.dji_media_server")) return false;
    if (!c->releasing && !running("init.svc.dji_sdrs_agent")) {
        /* A running stock SDR agent and a live internal OpenIPC receiver
         * are exclusive. Bind the alternative to this exact viewer. */
        extern bool openipc_radio_bound(int, bool *);
        bool handoff = false;
        if (!openipc_radio_bound(c->menu, &handoff)) {
            if (handoff) {
                c->reason = "selection";
                cancel = 1;
            }
            return false;
        }
    }
    struct owners p;
    bool ok = read_display_owners(&p) && permitted(p, c->menu, c->sink ? getpid() : 0);
    if (!ok) {
        printf("NATIVE_GUARD video=%d menu=%d self=%d\n", p.video, p.menu, getpid());
        return false;
    }
    if (!tg_menu_healthy(p.menu)) return false;
    c->menu = p.menu;
    c->video = p.video;
    return true;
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
            openipc_measure(now_us() / 1000, c->sent_bytes);
        if (!c->scanned) c->first_scan = s;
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

static OMX_ERRORTYPE event(OMX_HANDLETYPE h, OMX_PTR app, OMX_EVENTTYPE type,
                           OMX_U32 a, OMX_U32 b, OMX_PTR extra)
{
    struct client *c = app;
    (void)extra;
    if (type == OMX_EventCmdComplete && a == OMX_CommandStateSet)
        atomic_store(h == c->dec ? &c->state : &c->sink_state, b);
    if (type == OMX_EventError) atomic_store(&c->error, a ? a : 1);
    if (type == OMX_EventBufferFlag && (b & OMX_BUFFERFLAG_EOS)) atomic_store(&c->eos, 1);
    return OMX_ErrorNone;
}

static void returned(struct slots *s, OMX_BUFFERHEADERTYPE *buf, struct client *c)
{
    for (unsigned i = 0; i < s->count; ++i)
        if (s->buf[i] == buf) {
            if (atomic_fetch_or(&s->free, 1u << i) & (1u << i)) atomic_store(&c->error, 1);
            return;
        }
    atomic_store(&c->error, 2);
}

static OMX_ERRORTYPE empty_done(OMX_HANDLETYPE h, OMX_PTR app, OMX_BUFFERHEADERTYPE *b)
{
    struct client *c = app;
    if (h != c->dec) {
        atomic_store(&c->error, 4);
        return OMX_ErrorNone;
    }
    atomic_fetch_add(&c->returned, 1);
    returned(&c->in, b, c);
    return OMX_ErrorNone;
}

static OMX_ERRORTYPE fill_done(OMX_HANDLETYPE h, OMX_PTR app, OMX_BUFFERHEADERTYPE *b)
{
    struct client *c = app;
    (void)h;
    /* The tunnel owns every output buffer. A callback for a buffer we
     * never allocated means the negotiated layout has been lost. */
    (void)b;
    atomic_store(&c->error, 2);
    return OMX_ErrorNone;
}

static OMX_CALLBACKTYPE callbacks = {event, empty_done, fill_done};

static bool await_state(struct client *c, OMX_HANDLETYPE h, OMX_STATETYPE target)
{
    atomic_uint *current = h == c->dec ? &c->state : &c->sink_state;
    uint64_t end = now_us() + 1000000;
    do {
        if (atomic_load(current) == (unsigned)target) return true;
        usleep(2000);
    } while (now_us() < end);
    return false;
}

static bool state(struct client *c, OMX_HANDLETYPE h, OMX_STATETYPE target)
{
    return !c->api.SendCommand(h, OMX_CommandStateSet, target, NULL) &&
           await_state(c, h, target);
}

/* With tunneled buffers the decoder cannot finish its idle transition
 * until the renderer has returned its final buffer. Request both first. */
static bool idle(struct client *c)
{
    bool decoder = atomic_load(&c->state) == OMX_StateExecuting;
    bool renderer = c->sink && atomic_load(&c->sink_state) == OMX_StateExecuting;
    bool ok = true;
    if (decoder && c->api.SendCommand(c->dec, OMX_CommandStateSet, OMX_StateIdle, NULL)) ok = false;
    if (renderer && c->api.SendCommand(c->sink, OMX_CommandStateSet, OMX_StateIdle, NULL)) ok = false;
    if (renderer && !await_state(c, c->sink, OMX_StateIdle)) ok = false;
    if (decoder && !await_state(c, c->dec, OMX_StateIdle)) ok = false;
    return ok;
}

static bool get_port(struct client *c, OMX_HANDLETYPE h,
                     OMX_PARAM_PORTDEFINITIONTYPE *p, unsigned port)
{
    memset(p, 0, sizeof *p);
    p->nSize = sizeof *p;
    p->nVersion.s.nVersionMajor = 1;
    p->nPortIndex = port;
    return !c->api.GetParameter(h, OMX_IndexParamPortDefinition, p) &&
           p->eDir == (h == c->dec && port ? OMX_DirOutput : OMX_DirInput);
}

static bool prepare_port(struct client *c, OMX_HANDLETYPE h, unsigned port, struct slots *s)
{
    OMX_PARAM_PORTDEFINITIONTYPE p;
    if (!get_port(c, h, &p, port)) return false;
    OMX_VIDEO_PORTDEFINITIONTYPE *v = &p.format.video;
    bool raw = h == c->sink || port;
    bool aux = h == c->sink && port;
    v->nFrameWidth = aux ? 640 : 1920;
    v->nFrameHeight = aux ? 360 : 1080;
    v->nStride = v->nFrameWidth;
    v->nSliceHeight = v->nFrameHeight;
    v->xFramerate = 60 << 16;
    if (raw) {
        v->eCompressionFormat = OMX_VIDEO_CodingUnused;
        v->eColorFormat = OMX_COLOR_FormatYUV420SemiPlanar;
    } else {
        /* N3 uses the Android IL HEVC enum. The component name alone
         * still defaults port 0 to AVC, even on the HEVC handle. */
        v->eCompressionFormat = (OMX_VIDEO_CODINGTYPE)11;
        v->eColorFormat = OMX_COLOR_FormatUnused;
        p.nBufferSize = MAX_AU;
    }
    unsigned n = raw ? 7 : 3;
    p.nBufferCountActual = n >= p.nBufferCountMin ? n : p.nBufferCountMin;
    if (p.nBufferCountActual > MAX_SLOTS ||
        c->api.SetParameter(h, OMX_IndexParamPortDefinition, &p) ||
        !get_port(c, h, &p, port)) return false;
    if ((!raw && (int)v->eCompressionFormat != 11) ||
        (raw && v->eColorFormat != OMX_COLOR_FormatYUV420SemiPlanar) ||
        v->nFrameWidth != (aux ? 640u : 1920u) || v->nFrameHeight != (aux ? 360u : 1080u) ||
        !p.nBufferCountActual || p.nBufferCountActual > MAX_SLOTS) return false;
    if (!s) return true; /* OMX owns both ends of the tunnel. */
    if (!p.nBufferSize ||
        p.nBufferSize > (raw ? 5u : 6u) * MAX_AU ||
        (uint64_t)p.nBufferSize * p.nBufferCountActual > (raw ? 36u : 18u) * MAX_AU) return false;
    for (unsigned i = 0; i < p.nBufferCountActual; i++) {
        if (c->api.AllocateBuffer(h, &s->buf[i], port, NULL, p.nBufferSize) ||
            !s->buf[i]) return false;
        ++s->count;
    }
    atomic_store(&s->free, (1u << s->count) - 1);
    return true;
}

static OMX_BUFFERHEADERTYPE *take(struct slots *s)
{
    unsigned bits = atomic_load(&s->free);
    if (!bits) return NULL;
    unsigned i = (unsigned)__builtin_ctz(bits);
    atomic_fetch_and(&s->free, ~(1u << i));
    return s->buf[i];
}

static bool submit(struct client *c, const uint8_t *data, unsigned size, OMX_U32 flags)
{
    uint64_t end = now_us() + 450000;
    while (!atomic_load(&c->error) && !cancel && now_us() < end) {
        OMX_BUFFERHEADERTYPE *b = take(&c->in);
        if (!b) { usleep(1000); continue; }
        if (!b->pBuffer || size > b->nAllocLen) return false;
        if (size) memcpy(b->pBuffer, data, size);
        b->nOffset = 0;
        b->nFlags = flags;
        b->nFilledLen = size;
        b->nTimeStamp = (OMX_TICKS)c->sent * 1000000 / 60;
        return !c->api.EmptyThisBuffer(c->dec, b);
    }
    return false;
}

static int picture(void *context, const uint8_t *data, uint32_t size)
{
    struct client *c = context;
    if (cancel) return -1;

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
                c->reason = "diagnostic-busy";
                return -1;
            }
        } else {
            if (fd < 0) { c->reason = "diagnostic-open"; return -1; }
            bool ok = sample(c);
            close(fd);
            if (!ok) {
                if (!c->reason) c->reason = "sample";
                return -1;
            }
            c->next_sample = now_us() + 100000;
        }
    }
    unsigned config = nir_hevc_config_bytes(data, size);
    if (!config || config >= size) { c->reason = "format"; return -1; }
    uint64_t due = frame_due(&c->clock, now_us(), c->input->queued_after);
    struct timespec wake = {(time_t)(due / 1000000), (long)(due % 1000000) * 1000};
    while (!cancel && clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &wake, NULL) == EINTR) {}
    if (!submit(c, data, size, OMX_BUFFERFLAG_ENDOFFRAME)) {
        c->reason = cancel ? "cancel" : "submit";
        return -1;
    }
    ++c->sent;
    c->sent_bytes += size;
    return 0;
}

/* N3 latency_first_lvpipe renderer settings. Same port/lifecycle convention
 * as OpenN3Display's pc_omx, but no AVC parser, auxiliary frames or OSD. */
static bool connect_display(struct client *c)
{
    if (!unchanged(c) || c->video) return false;
    OMX_ERRORTYPE e = c->api.GetHandle(&c->sink, "OMX.dji.iv_renderer.yuv.extra_blending",
                                        c, &callbacks);
    if (e || !c->sink) {
        printf("NATIVE_RENDERER open=%x\n", e);
        return false;
    }
    atomic_store(&c->sink_state, OMX_StateLoaded);
    static const char url[] =
        "{\"config_file\":\"/etc/display_frame_rate_map.json\",\"enable_aux_liveview\":false,"
        "\"sub_stream_h_offset\":144,\"sub_stream_v_offset\":64,\"sub_stream_width\":496,"
        "\"sub_stream_height\":280,\"notify_sub_stream_alive_status\":true}";
    struct { OMX_U32 size, version; char text[504]; } uri = {sizeof url + 12, 1, {0}};
    memcpy(uri.text, url, sizeof url);
    e = c->api.SetParameter(c->sink, OMX_IndexParamContentURI, &uri);
    if (e) {
        printf("NATIVE_RENDERER config=%x\n", e);
        return false;
    }
    return prepare_port(c, c->sink, 0, NULL) && prepare_port(c, c->sink, 1, &c->sub) &&
           unchanged(c) && !c->api.SetupTunnel(c->dec, 1, c->sink, 0);
}

static bool start(struct client *c)
{
    if (!prepare_port(c, c->dec, 0, &c->in) ||
        !prepare_port(c, c->dec, 1, NULL)) return false;
    if (!connect_display(c)) return false;
    return unchanged(c) && state(c, c->dec, OMX_StateIdle) &&
           state(c, c->sink, OMX_StateIdle) &&
           unchanged(c) && state(c, c->dec, OMX_StateExecuting) &&
           state(c, c->sink, OMX_StateExecuting);
}

static bool finish(struct client *c)
{
    uint64_t end = now_us() + 120000;
    while (now_us() < end && !cancel && !atomic_load(&c->error)) {
        if (!sample(c)) return false;
        usleep(5000);
    }
    if (cancel || !submit(c, NULL, 0, OMX_BUFFERFLAG_EOS)) return false;
    end = now_us() + 800000;
    while (!cancel && !atomic_load(&c->eos) && now_us() < end && !atomic_load(&c->error)) {
        if (!sample(c)) return false;
        usleep(5000);
    }
    /* EOS can precede the final output callback. */
    usleep(40000);
    if (cancel || !c->sent || !sample(c) || atomic_load(&c->error) ||
        !atomic_load(&c->eos) || atomic_load(&c->returned) < c->sent) return false;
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
    if (!hal_init() || pc_omx_api_load(&c.api) || c.api.Init()) {
        if (input.queue) nir_live_drain(&input, NULL, NULL);
        return 3;
    }
    OMX_ERRORTYPE opened = c.api.GetHandle(&c.dec, "OMX.dji.video_decoder.hevc.vc8000d", &c, &callbacks);
    if (opened || !c.dec) {
        printf("NATIVE_OPEN failed=%x\n", opened);
        if (input.queue) nir_live_drain(&input, NULL, NULL);
        c.api.Deinit();
        return 4;
    }
    atomic_store(&c.state, OMX_StateLoaded);
    int result = 5;
    if (start(&c) && tg_view_start(&c.view, c.menu)) {
        alarm(0); /* Signal loss is allowed for the duration of the selection. */
        rc = nir_live_drain(&input, picture, &c);
        alarm(8);
        /* Scanout progress proves buffer delivery only. Visibility also
         * depends on the UI layer controlled by the preload module. */
        if (!rc && finish(&c)) result = 0;
        if (cancel && c.scanned && c.video == getpid() &&
            c.last_scan.frames != c.first_scan.frames && !atomic_load(&c.error))
            result = 0;
        tg_view_stop(&c.view);
        if (atomic_load(&c.view.failed)) result = 6;
    }
    if (input.queue) nir_live_drain(&input, NULL, NULL);
    /* The receiver path can already be returning to DJI when a user leaves.
     * From here on the only HAL operations are to release our handles.
     * UI, MEDIA and display state are still checked after deinit. */
    c.releasing = true;
    if (!idle(&c)) {
        c.reason = "idle";
        printf("NATIVE_CLOSE idle failed decoder=%u renderer=%u\n",
               atomic_load(&c.state), atomic_load(&c.sink_state));
        result = 6;
    }
    for (unsigned i = 0; i < c.in.count; ++i)
        if (c.api.FreeBuffer(c.dec, 0, c.in.buf[i])) { puts("NATIVE_CLOSE input"); result = 6; }
    for (unsigned i = 0; i < c.sub.count; ++i)
        if (c.api.FreeBuffer(c.sink, 1, c.sub.buf[i])) { puts("NATIVE_CLOSE sub"); result = 6; }
    if (c.sink && c.api.FreeHandle(c.sink)) { puts("NATIVE_CLOSE renderer"); result = 6; }
    c.sink = NULL;
    if (c.api.FreeHandle(c.dec)) { puts("NATIVE_CLOSE dec"); result = 6; }
    if (c.api.Deinit()) { puts("NATIVE_CLOSE deinit"); result = 6; }
    if (!unchanged(&c)) { c.reason = "final-owner"; result = 6; }
    openipc_summary(AT_FDCWD, "video.report",
                    "viewer=%d rc=%d au=%u sent=%" PRIu64 " trimmed=%u peak=%u peak_bytes=%u"
                    " frames=%u dropped=%u error=%x input=%d cancel=%d reason=%s"
                    " hevc_bytes=%" PRIu64 " resets=%" PRIu64 " catchup=%" PRIu64 " hold_us=%" PRIu64 "\n",
                    getpid(), result, input.records, c.sent, input.trimmed,
                    input.peak_records, input.peak_bytes,
                    (uint32_t)(c.last_scan.frames - c.first_scan.frames),
                    (uint32_t)(c.last_scan.drops - c.first_scan.drops), atomic_load(&c.error),
                    rc, (int)cancel, c.reason ? c.reason : "none",
                    c.sent_bytes, c.clock.resets, c.clock.catchup, c.clock.max_hold);
    return result;
}
