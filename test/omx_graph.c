/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Run the actual N3 graph with an in-memory OpenMAX IL implementation.
 * Components finish a transition only after both tunnel ends are ready. */
#include "omx_graph.h"
#include <assert.h>
#include <string.h>

struct component {
    OMX_PARAM_PORTDEFINITIONTYPE ports[4];
    OMX_BUFFERHEADERTYPE buffers[MAX_SLOTS];
    unsigned allocated;
    bool open;
};
static struct component nodes[COMPONENTS];
static struct omx_graph graph;
static OMX_CALLBACKTYPE *callbacks;
static unsigned opened, live, pending, tunnels, spare;
static bool missing_sender, occupied, fail_close, fail_execute, late_port_error;

static int id(OMX_HANDLETYPE h)
{
    struct component *n = h;
    assert(n >= nodes && n < nodes + COMPONENTS && n->open);
    return (int)(n - nodes);
}

static bool guard(void *ctx, bool vacant)
{
    assert(ctx == nodes);
    return !vacant || !occupied;
}

static OMX_ERRORTYPE acquire(OMX_HANDLETYPE *out, OMX_STRING name, OMX_PTR app,
                             OMX_CALLBACKTYPE *cb)
{
    const char *names[] = {"vc8000d", "video_splitter", "extra_blending", "lazymode", "mdc_sender"};
    int i = 0;
    while (i < COMPONENTS && !strstr(name, names[i])) ++i;
    assert(i < COMPONENTS && !nodes[i].open && app == &graph);
    if (missing_sender && i == SENDER) return OMX_ErrorComponentNotFound;
    callbacks = cb;
    struct component *n = &nodes[i];
    *n = (struct component){.open = true};
    for (unsigned p = 0; p < 4; ++p) {
        n->ports[p].nPortIndex = p;
        n->ports[p].bEnabled = OMX_TRUE;
        n->ports[p].nBufferSize = 1382400; /* decoder default, too small for 1080p */
        n->ports[p].eDir = i != DISPLAY && p ? OMX_DirOutput : OMX_DirInput;
    }
    *out = n;
    ++opened;
    ++live;
    return OMX_ErrorNone;
}

static OMX_ERRORTYPE release(OMX_HANDLETYPE h)
{
    int i = id(h);
    assert(!pending && !nodes[i].allocated);
    if (graph.clean) assert(graph.phase[i] == OMX_StateLoaded);
    nodes[i].open = false;
    --live;
    return fail_close ? OMX_ErrorHardware : OMX_ErrorNone;
}

static OMX_ERRORTYPE get(OMX_HANDLETYPE h, OMX_INDEXTYPE index, OMX_PTR data)
{
    OMX_PARAM_PORTDEFINITIONTYPE *p = data;
    assert(index == OMX_IndexParamPortDefinition && p->nPortIndex < 4);
    *p = nodes[id(h)].ports[p->nPortIndex];
    return OMX_ErrorNone;
}

static OMX_ERRORTYPE set(OMX_HANDLETYPE h, OMX_INDEXTYPE index, OMX_PTR data)
{
    int i = id(h);
    if (index == OMX_IndexParamContentURI) {
        assert(i == DISPLAY || i == SENDER);
        return OMX_ErrorNone;
    }
    OMX_PARAM_PORTDEFINITIONTYPE *p = data;
    assert(index == OMX_IndexParamPortDefinition && p->nPortIndex < 4);
    if (graph.clean && ((i == DECODER && p->nPortIndex == 1) || i == SPLIT)) {
        assert(p->format.video.nStride == 2048 && p->nBufferSize == 3317760);
        assert(p->format.video.eColorFormat == OMX_COLOR_FormatYUV420SemiPlanar);
    }
    nodes[i].ports[p->nPortIndex] = *p;
    return OMX_ErrorNone;
}

static OMX_ERRORTYPE allocate(OMX_HANDLETYPE h, OMX_BUFFERHEADERTYPE **out,
                              OMX_U32 port, OMX_PTR app, OMX_U32 size)
{
    int i = id(h);
    assert(!app && size && ((i == DECODER && !port) || (i == DISPLAY && port == 1)));
    assert(nodes[i].allocated < MAX_SLOTS);
    *out = &nodes[i].buffers[nodes[i].allocated++];
    return OMX_ErrorNone;
}

static OMX_ERRORTYPE free_buffer(OMX_HANDLETYPE h, OMX_U32 port, OMX_BUFFERHEADERTYPE *b)
{
    int i = id(h);
    assert(port == (unsigned)(i == DISPLAY) && nodes[i].allocated);
    assert(b >= nodes[i].buffers && b < nodes[i].buffers + MAX_SLOTS);
    --nodes[i].allocated;
    if (late_port_error && i == DECODER && !nodes[i].allocated) {
        assert(graph.releasing);
        callbacks->EventHandler(h, &graph, OMX_EventError, OMX_ErrorPortUnpopulated, port, NULL);
    }
    return OMX_ErrorNone;
}

static OMX_ERRORTYPE connect_ports(OMX_HANDLETYPE from, OMX_U32 port, OMX_HANDLETYPE to, OMX_U32 in)
{
    int src = id(from), dst = id(to);
    assert(!in);
    if (!graph.clean) assert(src == DECODER && port == 1 && dst == DISPLAY);
    else assert((src == DECODER && port == 1 && dst == SPLIT) ||
                (src == SPLIT && port == 1 && dst == DISPLAY) ||
                (src == SPLIT && port == 2 && dst == COPY) ||
                (src == COPY && port == 1 && dst == SENDER));
    ++tunnels;
    return OMX_ErrorNone;
}

static OMX_ERRORTYPE command(OMX_HANDLETYPE h, OMX_COMMANDTYPE cmd, OMX_U32 target, OMX_PTR data)
{
    int i = id(h);
    assert(!data);
    if (cmd == OMX_CommandPortDisable) {
        assert(i == SPLIT && target == 3);
        ++spare;
        return callbacks->EventHandler(h, &graph, OMX_EventCmdComplete, cmd, target, NULL);
    }
    assert(cmd == OMX_CommandStateSet);
    if (!pending) {
        if (graph.clean && !graph.releasing) assert(i == SENDER && spare);
        else assert(i == DECODER);
    }
    if (++pending == live) {
        pending = 0;
        for (int n = 0; n < COMPONENTS; ++n)
            if (nodes[n].open)
                callbacks->EventHandler(&nodes[n], &graph, OMX_EventCmdComplete, cmd, target, NULL);
        if (graph.clean && fail_execute && target == OMX_StateExecuting)
            callbacks->EventHandler(&nodes[SENDER], &graph, OMX_EventError, OMX_ErrorHardware, 0, NULL);
    }
    return OMX_ErrorNone;
}

static void reset(void)
{
    assert(!pending && !live);
    opened = tunnels = spare = 0;
    missing_sender = occupied = fail_close = fail_execute = late_port_error = false;
    graph = (struct omx_graph){
        .guard = guard, .context = nodes,
        .api = {.GetHandle = acquire, .FreeHandle = release, .SendCommand = command,
                .AllocateBuffer = allocate, .FreeBuffer = free_buffer, .SetupTunnel = connect_ports,
                .GetParameter = get, .SetParameter = set}
    };
}

int main(void)
{
    reset();
    assert(omx_graph_open(&graph) && graph.clean && !graph.fallback);
    assert(opened == 5 && tunnels == 4 && spare == 1);
    OMX_BUFFERHEADERTYPE *b = omx_graph_take(&graph);
    assert(b && graph.in.count == 3 && graph.sub.count == 7);
    callbacks->EmptyBufferDone(&nodes[DECODER], &graph, b);
    assert(graph.returned == 1 && !graph.error);
    assert(omx_graph_close(&graph) && !live);

    /* A late port error is observable even if every release succeeds.
     * No component may remain attached when the stock player takes over. */
    reset();
    late_port_error = true;
    assert(omx_graph_open(&graph) && graph.clean && !graph.error);
    assert(omx_graph_close(&graph) && !live && !graph.blocked);
    assert(graph.error == (unsigned)OMX_ErrorPortUnpopulated && graph.error_at == DECODER + 1);
    for (unsigned i = 0; i < COMPONENTS; ++i) assert(!graph.node[i] && !nodes[i].allocated);

    reset();
    missing_sender = true;
    assert(omx_graph_open(&graph) && !graph.clean && graph.fallback);
    assert(tunnels == 1 && live == 2 && opened == 6);
    assert(omx_graph_close(&graph));

    reset();
    fail_execute = true;
    assert(omx_graph_open(&graph) && !graph.clean && !graph.error);
    assert(live == 2 && graph.fallback_error == (unsigned)OMX_ErrorHardware && graph.fallback_node == SENDER + 1);
    assert(omx_graph_close(&graph));

    reset();
    missing_sender = fail_close = true;
    assert(!omx_graph_open(&graph) && !live && opened == 4);
    reset();
    occupied = true;
    assert(!omx_graph_open(&graph) && !opened && !live);
    return 0;
}
