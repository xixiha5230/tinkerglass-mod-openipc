/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* EW aircraft menu ABI on ZV300 01.00.0900. Only newly allocated objects
 * are populated here. Do not retain weak pointers between menu openings. */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdbool.h>
#include <string.h>
#include "tg.h"
#include "tg_sym.h"
#include "aircraft.h"
#include "channel.h"

struct menu_data {
    uint8_t common[32];
    void *value;
    uint8_t bindings[88];
    void *caption, *id;
    int32_t type;
};
_Static_assert(sizeof(struct menu_data) == 152 && offsetof(struct menu_data, caption) == 128 &&
               offsetof(struct menu_data, type) == 144, "N3 menu ABI");

enum { AIRCRAFT = 23, W = 200, H = 120 };
struct bitmap_map { uint8_t *base; int32_t dx, dy; };
static struct {
    void *(*new_object)(void *, uintptr_t);
    void *(*new_string)(const char *);
    void *(*share)(void *);
    struct menu_data *(*copy)(const void *);
    void *value_type, *bitmap_type;
    void (*attach)(void *, void *);
    void *(*create)(int, uint64_t, uint64_t, int);
    struct bitmap_map *(*lock)(void *, int, uint64_t, uint64_t, int, int);
    void (*unlock)(struct bitmap_map *);
    void (*release)(void *);
} ew;

bool openipc_tile_init(void)
{
    static bool ready;
    if (ready) return true;
    ew.new_object = tg_sym("EwNewObjectIndirect");
    ew.new_string = tg_sym("EwNewStringAnsi");
    ew.share = tg_sym("EwShareString");
    ew.copy = tg_sym("MxBindableMenuItemData_CreateCopy");
    ew.value_type = tg_sym("__vmt_MxBindableMenuItemIndexedImageValue");
    ew.bitmap_type = tg_sym("__vmt_ResourcesBitmap");
    ew.attach = tg_sym("MxBindableMenuItemIndexedImageValue_OnSetBitmap");
    ew.create = tg_sym("EwCreateBitmap");
    ew.lock = tg_sym("EwLockBitmap");
    ew.unlock = tg_sym("EwUnlockBitmap");
    ew.release = tg_sym("EwFreeBitmap");
    ready = ew.new_object && ew.new_string && ew.share && ew.copy && ew.value_type;
    return ready;
}

/* The Tinkerglass artwork is straight RGBA. Convert it to premultiplied
 * BGRA once during initialization, outside menu layout and video playback. */
static uint8_t pixels[H][W][4];
static bool loaded;

bool openipc_load_asset(const tg_host *host)
{
    char root[384], path[412];
    if (!host->path || host->path(TG_PATH_KIND_FILES, NULL, root, sizeof root) <= 0)
        return false;
    int n = snprintf(path, sizeof path, "%s/assets/tile.rgba", root);
    if (n <= 0 || (size_t)n >= sizeof path) return false;
    FILE *file = fopen(path, "rb");
    if (!file) return false;
    const uint8_t expected[] = {'N','C','0','1', W,0,0,0, H,0,0,0};
    uint8_t header[sizeof expected];
    loaded = fread(header, 1, sizeof header, file) == sizeof header &&
             memcmp(header, expected, sizeof header) == 0 &&
             fread(pixels, 1, sizeof pixels, file) == sizeof pixels &&
             fgetc(file) == EOF && !ferror(file);
    fclose(file);
    if (!loaded) return false;
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            uint8_t *p = pixels[y][x];
            unsigned a = p[3], red = p[0];
            p[0] = (p[2] * a + 127) / 255;
            p[1] = (p[1] * a + 127) / 255;
            p[2] = (red * a + 127) / 255;
        }
    }
    return true;
}

static void *logo_bitmap(void)
{
    if (!loaded || !ew.create || !ew.lock || !ew.unlock ||
        !ew.bitmap_type || !ew.attach || !ew.release)
        return NULL;
    uint64_t wh = ((uint64_t)H << 32) | W;
    uint8_t *bmp = ew.create(0, wh, 0, 1);
    if (!bmp) return NULL;
    struct bitmap_map *map = ew.lock(bmp, 0, 0, wh, 0, 1);
    bool ok = map && map->base && map->dx == 4 && map->dy >= W * 4 && map->dy <= 8192;
    if (ok) {
        for (int y = 0; y < H; ++y)
            memcpy(map->base + y * map->dy, pixels[y], sizeof pixels[y]);
    }
    if (map) ew.unlock(map);
    uint8_t *image = ok ? ew.new_object(ew.bitmap_type, 0) : NULL;
    if (!image) { ew.release(bmp); return NULL; }
    /* The ResourcesBitmap owns the original image and its frame geometry. */
    memcpy(image + 40, &bmp, sizeof bmp);
    memcpy(image + 48, bmp + 12, 4);
    memcpy(image + 52, bmp + 20, 4);
    memcpy(image + 56, bmp + 4, 8);
    image[65] = 1;
    return image;
}

void *openipc_tile(void *source, int count, void *(*at)(void *, int))
{
    for (int index = 0; index < count; ++index) {
        const struct menu_data *origin = at(source, index);
        if (!origin || origin->type != AIRCRAFT) continue;
        struct menu_data *row = ew.copy(origin);
        if (!row || row == origin || row->type != AIRCRAFT) return NULL;
        void *caption = ew.new_string("OpenIPC");
        void *value = ew.new_object(ew.value_type, 0);
        if (!caption || !value) return NULL;
        row->value = value;
        row->caption = caption;
        row->id = ew.share(caption);
        void *icon = logo_bitmap();
        if (icon) ew.attach(value, icon);
        return row;
    }
    return NULL;
}

/* The native Status provider themes kind 6 with a full-width label and
 * an indexed icon. Its fallback kind 0 is a narrow base widget, which also
 * breaks directional navigation to Switch Aircraft. Populate only new
 * objects and let the firmware own focus, layout and text rendering. */
void *openipc_status_item(enum openipc_page page, unsigned channel)
{
    if (!channel || page == PAGE_DJI || page == PAGE_SWITCH) return NULL;
    void *type = tg_sym("__vmt_MxBindableMenuItemData");
    struct menu_data *(*make)(void *, uintptr_t) = tg_sym("EwNewObjectIndirect");
    void *(*str)(const char *, int) = tg_sym("EwNewStringUtf8");
    void *(*share)(void *) = tg_sym("EwShareString");
    /* The first frame of NotificationDot is a green check. */
    void *icon = tg_sym(page == PAGE_VIDEO ? "DuImageNotificationDot" : "DuImageCameraIconBitmap");
    void *(*load)(void *, void *) = tg_sym("EwLoadResource");
    if (!type || !make || !str || !share || !icon || !load || !openipc_tile_init() ||
        !ew.bitmap_type || !ew.attach) return NULL;
    const char *message = page == PAGE_VIDEO ? "正在接收视频" :
                          page == PAGE_PLAYBACK ? "回放期间暂停接收" :
                          page == PAGE_GAP ? "视频中断，等待恢复" : "等待视频信号";
    char text[112];
    int len = snprintf(text, sizeof text, "%s     CH %u · %u MHz · %s",
                       message, channel, tune_frequency(channel), tune_mode(channel, openipc_selected_width()));
    if (len < 1 || (size_t)len >= sizeof text) return NULL;
    struct menu_data *data = make(type, 0);
    if (!data || data->type || data->value) return NULL;
    void *value = make(ew.value_type, 0);
    void *bitmap = load(icon, ew.bitmap_type);
    if (!value || !bitmap) return NULL;
    ew.attach(value, bitmap);
    data->value = value;
    data->type = 6;
    void *caption = str(text, len);
    if (!caption) return NULL;
    data->caption = share(caption);
    return data->caption ? data : NULL;
}
