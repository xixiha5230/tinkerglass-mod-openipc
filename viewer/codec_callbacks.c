/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The N3 codec requires these four optional debug callbacks. Provide a
 * process-local handle without recording compressed video or frame dumps. */
static char codec_debug_context[256];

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
