/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef OPENIPC_STORAGE_H
#define OPENIPC_STORAGE_H
#include "card_mount.h"
#include <stddef.h>

/* ZV300 01.00.0900. The stock media service calls the physical SD slot
 * INTERNAL. The slot number by itself does not prove the destination.
 * Use the currently selected volume in the same reply StorageManager
 * reads. Never set the volume, format it or ask for any filenames. */
enum stock_target { TARGET_UNKNOWN, TARGET_OTHER, TARGET_SD_OFFLINE, TARGET_SD_READY };
struct storage_entry {
    uint32_t reserved, status, kind, index;
    uint8_t details[0x1c];
    char root[128], filesystem[32];
};
struct media_volumes {
    uint32_t selected;
    struct storage_entry slot[4];
};
_Static_assert(sizeof(struct media_volumes) == 0x334 &&
               sizeof(struct storage_entry) == 0xcc &&
               offsetof(struct storage_entry, status) == 4 &&
               offsetof(struct storage_entry, root) == 0x2c &&
               offsetof(struct storage_entry, filesystem) == 0xac, "N3 STO_AllDevInfo");
typedef int (*volume_reader)(void *, struct media_volumes *);

static inline enum stock_target panel_target(void *handle, volume_reader read)
{
    struct media_volumes volumes = {.selected = UINT32_MAX};
    if (!handle || !read || read(handle, &volumes) || volumes.selected >= 4)
        return TARGET_UNKNOWN;
    const struct storage_entry *s = &volumes.slot[volumes.selected];
    if (s->index != volumes.selected || !s->root[0] ||
        !memchr(s->root, 0, sizeof s->root)) return TARGET_UNKNOWN;
    if (strcmp(s->root, N3_CARD_PATH) && strcmp(s->root, N3_CARD_PATH "/"))
        return TARGET_OTHER;
    /* The stock SD card model translates service status 1 to normal. */
    return s->status == 1 ? TARGET_SD_READY : TARGET_SD_OFFLINE;
}

#ifdef __ANDROID__
/* On this N3 the stock storage slot called INTERNAL is the card. Check
 * the actual removable partition, both mount flags and USB device state.
 * Do not create /DCIM or try another volume on failure. */
static inline enum panel_card physical_card(void)
{
    enum panel_card usb = card_usb_status();
    if (usb != CARD_READY) return usb;
    struct stat dev, sd;
    struct statvfs space;
    if (stat("/dev/block/mmcblk1p1", &dev) || !S_ISBLK(dev.st_mode) ||
        lstat(N3_CARD_PATH, &sd) || !S_ISDIR(sd.st_mode) || sd.st_dev != dev.st_rdev)
        return CARD_ABSENT;
    FILE *table = fopen("/proc/self/mountinfo", "re");
    if (!table) return CARD_BLOCKED;
    enum panel_card state = card_mount(table, major(sd.st_dev), minor(sd.st_dev));
    fclose(table);
    if (state != CARD_READY) return state;
    if (statvfs(N3_CARD_PATH, &space) || (space.f_flag & ST_RDONLY)) return CARD_BLOCKED;
    if (!card_space(space.f_bavail, space.f_frsize)) return CARD_LOW;
    return card_usb_status();
}
#endif
#endif
