/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The OSD must leave a competing source's telemetry untouched. */
#include <assert.h>
#include "../preload/video_model.c"

void *openipc_background(void) { return NULL; }
static void *tg_sym_next(const char *name, void *current)
{
    (void)name;
    (void)current;
    return NULL;
}
static void *tg_sym(const char *name) { return tg_sym_next(name, NULL); }

static int read_value(void *model) { return *(int *)model; }
static void set_value(void *model, int value) { *(int *)model = value; }
static void set_live(void *model, uint8_t value) { *(bool *)model = value != 0; }

int main(void)
{
    const tg_host host = {0};
    assert(!openipc_bind_video(&host)); /* Unknown firmware shape. */
    bool receiving = false;
    int bitrate = 0, quality = 0;
    video = (struct video_binding){
        .source = &receiving, .update = set_live,
        .bitrate = &bitrate, .read_kbps = read_value, .update_kbps = set_value,
        .downlink = &quality, .read_quality = read_value, .update_quality = set_value
    };
    openipc_video_rate(8000, 90);
    assert(!receiving && !bitrate && !quality);
    openipc_video_state(true);
    openipc_video_rate(8000, 90);
    assert(receiving && bitrate == 8000 && quality == 90);
    openipc_video_rate(1234, 101);
    assert(bitrate == 8000 && quality == 90);

    quality = 75; /* Another source took over the signal field. */
    openipc_video_rate(7500, 60);
    assert(bitrate == 7500 && quality == 75);
    openipc_video_state(false);
    assert(!receiving && !bitrate && quality == 75);
    return 0;
}
