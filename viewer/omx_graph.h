/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef OPENIPC_OMX_GRAPH_H
#define OPENIPC_OMX_GRAPH_H

#include "pc_omx.h"
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <time.h>

enum { MAX_SLOTS = 16, MAX_AU = PC_OMX_MAX_AU };
_Static_assert(sizeof(OMX_U32) == 4 && sizeof(OMX_TICKS) == 8, "OMX IL ABI");

enum node { DECODER, SPLIT, DISPLAY, COPY, SENDER, COMPONENTS };
struct slots {
    OMX_BUFFERHEADERTYPE *buf[MAX_SLOTS];
    unsigned count;
    atomic_uint free;
};

/* Only two sets of buffers belong to the application. The native
 * component tunnels own all video frames, including the recorder tap. */
struct omx_graph {
    pc_omx_api_t api;
    _Atomic(OMX_HANDLETYPE) node[COMPONENTS];
    atomic_uint phase[COMPONENTS];
    atomic_bool spare_disabled;
    atomic_uint error, error_at, eos;
    atomic_uint_fast64_t returned;
    struct slots in, sub;
    bool clean, releasing;
    const char *reason, *fallback;
    unsigned blocked, fallback_error, fallback_node;
    bool (*guard)(void *context, bool require_vacant);
    void *context;
};

static inline uint64_t now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

/* Call close even after a partial open. A clean-output failure can
 * retry display-only once, after a successful close and lifecycle check. */
bool omx_graph_open(struct omx_graph *g);
bool omx_graph_close(struct omx_graph *g);
OMX_BUFFERHEADERTYPE *omx_graph_take(struct omx_graph *g);
#endif
