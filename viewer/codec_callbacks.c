/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The N3 codec requires these four optional debug callbacks. Provide a
 * process-local handle without recording compressed video or frame dumps. */
static char codec_debug_context[256];

/* On N3 01.00.0900 the media service already owns MDC. The OMX sender
 * also requests a provider on first use. Starting another one here
 * routes stock recorder callbacks into this short-lived viewer.
 *
 * MdcServiceProvider only counts references to this opaque resource.
 * Keep its identity local to this executable. The sender still has to
 * connect to the real service and configure the video channel. */
__attribute__((visibility("default")))
int mdc_service_start(void **resource)
{
    static char provider;
    if (!resource) return -1;
    *resource = &provider;
    return 0;
}

__attribute__((visibility("default")))
int debug_hub_init(void **output, void *config)
{
    (void)config;
    if (output) *output = (void *)codec_debug_context;
    return 0;
}

__attribute__((visibility("default")))
int debug_hub_deinit(void *handle)
{
    (void)handle;
    return 0;
}

__attribute__((visibility("default")))
int debug_hub_dump_stream_buffer(void *handle)
{
    (void)handle;
    return 0;
}

__attribute__((visibility("default")))
int debug_hub_dump_frame_buffer(void *handle)
{
    (void)handle;
    return 0;
}
