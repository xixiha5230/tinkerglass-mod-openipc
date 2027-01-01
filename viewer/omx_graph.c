/* SPDX-License-Identifier: GPL-3.0-or-later */
/* N3 liveview graph. Keep platform lifecycle checks and the HEVC
 * reader outside the OpenMAX IL lifecycle so the real sequence can
 * also run against a host implementation of the IL interface. */
#include "omx_graph.h"
#include <string.h>
#include <unistd.h>

static OMX_ERRORTYPE event(OMX_HANDLETYPE h, OMX_PTR app, OMX_EVENTTYPE type,
                           OMX_U32 a, OMX_U32 b, OMX_PTR extra)
{
    struct omx_graph *c = app;
    (void)extra;
    if (type == OMX_EventCmdComplete && a == OMX_CommandStateSet) {
        for (unsigned i = 0; i < COMPONENTS; ++i)
            if (h == c->node[i]) atomic_store(&c->phase[i], b);
    }
    if (type == OMX_EventCmdComplete && a == OMX_CommandPortDisable &&
        h == c->node[SPLIT] && b == 3)
        atomic_store(&c->spare_disabled, true);
    if (type == OMX_EventError) {
        unsigned zero = 0;
        if (atomic_compare_exchange_strong(&c->error, &zero, a ? a : 1))
            for (unsigned i = 0; i < COMPONENTS; ++i)
                if (c->node[i] == h) atomic_store(&c->error_at, 1 + i);
    }
    if (type == OMX_EventBufferFlag && (b & OMX_BUFFERFLAG_EOS)) atomic_store(&c->eos, 1);
    return OMX_ErrorNone;
}

static void returned(struct slots *s, OMX_BUFFERHEADERTYPE *buf, struct omx_graph *c)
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
    struct omx_graph *c = app;
    if (h != c->node[DECODER]) {
        atomic_store(&c->error, 4);
        return OMX_ErrorNone;
    }
    atomic_fetch_add(&c->returned, 1);
    returned(&c->in, b, c);
    return OMX_ErrorNone;
}

static OMX_ERRORTYPE fill_done(OMX_HANDLETYPE h, OMX_PTR app, OMX_BUFFERHEADERTYPE *b)
{
    struct omx_graph *c = app;
    (void)h;
    /* The tunnel owns every output buffer. A callback for a buffer we
     * never allocated means the negotiated layout has been lost. */
    (void)b;
    atomic_store(&c->error, 2);
    return OMX_ErrorNone;
}

static OMX_CALLBACKTYPE callbacks = {event, empty_done, fill_done};

static bool reached(struct omx_graph *c, unsigned i, OMX_STATETYPE target, uint64_t end)
{
    while (atomic_load(&c->phase[i]) != (unsigned)target) {
        if (now_us() >= end || (!c->releasing && atomic_load(&c->error))) {
            c->blocked |= 1u << i;
            return false;
        }
        usleep(2000);
    }
    return true;
}

/* The clean graph must have its consumers ready before the decoder
 * supplies buffers. Command both ends of every tunnel before waiting.
 * Direct display and shutdown retain the upstream-to-downstream order. */
static bool transition(struct omx_graph *c, OMX_STATETYPE target)
{
    bool pending[COMPONENTS] = {0}, ok = true;
    uint64_t end = now_us() + 1600000;
    for (unsigned j = 0; j < COMPONENTS; ++j) {
        unsigned i = c->clean && !c->releasing ? COMPONENTS - 1 - j : j;
        if (!c->node[i]) continue;
        if (c->releasing) {
            unsigned from = target == OMX_StateLoaded ? OMX_StateIdle : OMX_StateExecuting;
            if (atomic_load(&c->phase[i]) != from) continue;
        }
        OMX_ERRORTYPE rc = c->api.SendCommand(c->node[i], OMX_CommandStateSet, target, NULL);
        if (rc) {
            c->blocked |= 1u << i;
            if (!c->releasing) {
                atomic_store(&c->error_at, i + 1);
                atomic_store(&c->error, rc);
                return false;
            }
            ok = false;
        } else pending[i] = true;
    }
    for (unsigned i = 0; i < COMPONENTS; ++i)
        if (pending[i] && !reached(c, i, target, end)) ok = false;
    return ok && (c->releasing || !atomic_load(&c->error));
}

static bool get_port(struct omx_graph *c, OMX_HANDLETYPE h,
                     OMX_PARAM_PORTDEFINITIONTYPE *p, unsigned port)
{
    memset(p, 0, sizeof *p);
    p->nSize = sizeof *p;
    p->nVersion.s.nVersionMajor = 1;
    p->nPortIndex = port;
    return !c->api.GetParameter(h, OMX_IndexParamPortDefinition, p) &&
           p->eDir == (h != c->node[DISPLAY] && port ? OMX_DirOutput : OMX_DirInput);
}

static bool prepare_port(struct omx_graph *c, OMX_HANDLETYPE h, unsigned port, struct slots *s)
{
    OMX_PARAM_PORTDEFINITIONTYPE p;
    if (!get_port(c, h, &p, port)) return false;
    OMX_VIDEO_PORTDEFINITIONTYPE *v = &p.format.video;
    bool raw = h != c->node[DECODER] || port;
    bool aux = h == c->node[DISPLAY] && port;
    v->nFrameWidth = aux ? 640 : 1920;
    v->nFrameHeight = aux ? 360 : 1080;
    v->nStride = v->nFrameWidth;
    v->nSliceHeight = v->nFrameHeight;
    v->xFramerate = 60 << 16;
    if (raw) {
        /* VC8000D otherwise advertises a 720p allocation even with
         * 1080p geometry. Match the NV12 layout at both stock sinks. */
        if (c->clean && (h == c->node[DECODER] || h == c->node[SPLIT])) {
            v->nStride = PC_OMX_STRIDE;
            p.nBufferSize = PC_OMX_STRIDE * PC_OMX_H * 3u / 2u;
        }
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

OMX_BUFFERHEADERTYPE *omx_graph_take(struct omx_graph *c)
{
    struct slots *s = &c->in;
    unsigned bits = atomic_load(&s->free);
    if (!bits) return NULL;
    unsigned i = (unsigned)__builtin_ctz(bits);
    atomic_fetch_and(&s->free, ~(1u << i));
    return s->buf[i];
}

static bool component(struct omx_graph *c, enum node id, char *name)
{
    OMX_HANDLETYPE handle = NULL;
    if (c->api.GetHandle(&handle, name, c, &callbacks) || !handle) return false;
    atomic_store(&c->node[id], handle);
    atomic_store(&c->phase[id], OMX_StateLoaded);
    return true;
}

static bool configure(struct omx_graph *c, enum node id, const char *url)
{
    struct { OMX_U32 size, version; char text[504]; } uri = {0};
    size_t len = strlen(url) + 1;
    if (len > sizeof uri.text) return false;
    uri.size = (OMX_U32)len + 12;
    uri.version = 1;
    memcpy(uri.text, url, len);
    return !c->api.SetParameter(c->node[id], OMX_IndexParamContentURI, &uri);
}

static bool link_port(struct omx_graph *c, enum node src, unsigned port, enum node dst)
{
    return !c->api.SetupTunnel(c->node[src], port, c->node[dst], 0);
}

/* Mirror latency_first_lvpipe. The splitter shares the input port
 * definition with both outputs. The lazy copy isolates decoder buffers
 * from the media service. Neither branch needs application YUV buffers. */
static bool clean_output(struct omx_graph *c)
{
    static const char channel[] =
        "{\"channel_id\":1,\"device\":\"local_mdc\",\"name\":\"zv900_liveview_pigeon_chn\",\"type\":0}";
    c->reason = "record-components";
    if (!component(c, SPLIT, "OMX.dji.video_splitter.yuv") ||
        !component(c, COPY, "OMX.dji.camera_2d.lazymode") ||
        !component(c, SENDER, "OMX.dji.iv_renderer.yuv.mdc_sender")) return false;
    /* The standalone N3 splitter creates three outputs by default.
     * Only ports 1 and 2 are connected. An enabled, unpopulated third
     * port keeps the component in Loaded indefinitely. */
    c->reason = "spare-port";
    OMX_PARAM_PORTDEFINITIONTYPE p;
    if (get_port(c, c->node[SPLIT], &p, 3) && p.bEnabled) {
        if (c->api.SendCommand(c->node[SPLIT], OMX_CommandPortDisable, 3, NULL)) return false;
        uint64_t end = now_us() + 250000;
        while (!atomic_load(&c->spare_disabled)) {
            if (now_us() >= end || atomic_load(&c->error)) return false;
            usleep(2000);
        }
    }
    c->reason = "record-channel";
    if (!configure(c, SENDER, channel)) return false;
    c->reason = "record-ports";
    return prepare_port(c, c->node[SPLIT], 0, NULL) &&
           prepare_port(c, c->node[COPY], 0, NULL) &&
           prepare_port(c, c->node[COPY], 1, NULL) &&
           prepare_port(c, c->node[SENDER], 0, NULL);
}

static bool release_node(struct omx_graph *c, enum node id)
{
    if (!c->node[id]) return true;
    OMX_ERRORTYPE rc = c->api.FreeHandle(c->node[id]);
    c->node[id] = NULL;
    return !rc;
}

bool omx_graph_close(struct omx_graph *c)
{
    c->releasing = true;
    bool ok = transition(c, OMX_StateIdle);
    for (unsigned i = 0; i < c->in.count; ++i)
        if (c->api.FreeBuffer(c->node[DECODER], 0, c->in.buf[i])) ok = false;
    for (unsigned i = 0; i < c->sub.count; ++i)
        if (c->api.FreeBuffer(c->node[DISPLAY], 1, c->sub.buf[i])) ok = false;
    c->in.count = c->sub.count = 0;
    /* The MDC sender is also a media-service client. Return all tunnel
     * buffers and complete Loaded before freeing component handles. */
    if (c->clean && !transition(c, OMX_StateLoaded)) ok = false;
    for (int i = COMPONENTS - 1; i >= 0; --i)
        if (!release_node(c, (enum node)i)) ok = false;
    c->releasing = false;
    return ok;
}

static bool open_graph(struct omx_graph *c, bool clean)
{
    static const char display[] =
        "{\"config_file\":\"/etc/display_frame_rate_map.json\",\"enable_aux_liveview\":false,"
        "\"sub_stream_h_offset\":144,\"sub_stream_v_offset\":64,\"sub_stream_width\":496,"
        "\"sub_stream_height\":280,\"notify_sub_stream_alive_status\":true}";
    c->clean = clean;
    c->reason = "decoder";
    if (!component(c, DECODER, "OMX.dji.video_decoder.hevc.vc8000d")) return false;
    c->reason = "display-ports";
    if (!prepare_port(c, c->node[DECODER], 0, &c->in) || !prepare_port(c, c->node[DECODER], 1, NULL) ||
        !c->guard(c->context, true) ||
        !component(c, DISPLAY, "OMX.dji.iv_renderer.yuv.extra_blending") ||
        !configure(c, DISPLAY, display) || !prepare_port(c, c->node[DISPLAY], 0, NULL) ||
        !prepare_port(c, c->node[DISPLAY], 1, &c->sub) || !c->guard(c->context, false)) return false;

    if (clean) {
        if (!clean_output(c)) return false;
        c->reason = "record-tunnels";
        if (!link_port(c, DECODER, 1, SPLIT) || !link_port(c, SPLIT, 1, DISPLAY) ||
            !link_port(c, SPLIT, 2, COPY) || !link_port(c, COPY, 1, SENDER)) return false;
    } else if (!link_port(c, DECODER, 1, DISPLAY)) return false;
    c->reason = "initial-idle";
    if (!c->guard(c->context, false) || !transition(c, OMX_StateIdle)) return false;
    c->reason = "execute";
    if (!c->guard(c->context, false) || !transition(c, OMX_StateExecuting)) return false;
    c->reason = NULL;
    return true;
}

/* A recording branch failure must not take down the live feed.
 * Try the original display-only graph once, before submitting any AU. */
bool omx_graph_open(struct omx_graph *c)
{
    if (!c->guard || !c->guard(c->context, true)) return false;
    if (open_graph(c, true)) return true;
    if (!c->node[DISPLAY] || !c->sub.count) return false;
    c->fallback = c->reason;
    if (!omx_graph_close(c) || !c->guard(c->context, true)) return false;
    c->fallback_error = atomic_exchange(&c->error, 0);
    c->fallback_node = atomic_exchange(&c->error_at, 0);
    return open_graph(c, false);
}
