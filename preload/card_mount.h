/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef N3_CARD_MOUNT_H
#define N3_CARD_MOUNT_H
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum panel_card { CARD_ABSENT, CARD_SHARED, CARD_BLOCKED, CARD_READY, CARD_LOW, CARD_CHECKING };
#define N3_CARD_PATH "/mnt/media_rw/sdcard0"
#define N3_CARD_RESERVE (256ull << 20)

/* Match the pinned directory to this firmware's physical card. Neither
 * another FAT volume nor the internal media tree is a recording target. */
static inline enum panel_card card_mount(FILE *table, unsigned block_major, unsigned block_minor)
{
    char line[1024];
    enum panel_card found = CARD_ABSENT;
    while (fgets(line, sizeof line, table)) {
        if (!strchr(line, '\n')) return CARD_BLOCKED;
        if (!strstr(line, " " N3_CARD_PATH " ")) continue;
        unsigned maj, min;
        char root[2], path[64], options[128], kind[16], device[64], super[256];
        const char *fields = strstr(line, " - ");
        if (found != CARD_ABSENT || !fields ||
            sscanf(line, "%*u %*u %u:%u %1s %63s %127s", &maj, &min, root, path, options) != 5 ||
            sscanf(fields, " - %15s %63s %255s", kind, device, super) != 3 ||
            maj != block_major || min != block_minor || strcmp(root, "/") || strcmp(path, N3_CARD_PATH) ||
            (strcmp(kind, "exfat") && strcmp(kind, "vfat")) || strcmp(device, "/dev/block/vold/sdcard0") ||
            strcspn(options, ",") != 2 || strncmp(options, "rw", 2) ||
            strcspn(super, ",") != 2 || strncmp(super, "rw", 2)) return CARD_BLOCKED;
        found = CARD_READY;
    }
    return ferror(table) ? CARD_BLOCKED : found;
}

static inline bool card_space(uint64_t available, uint64_t block_bytes)
{
    return block_bytes && available > N3_CARD_RESERVE / block_bytes;
}

#ifdef __ANDROID__
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>
#include <sys/vfs.h>
#include <unistd.h>
#define UDC_STATE "/sys/class/udc/f9100000.usb/state"
#define CARD_DIR_FLAGS (O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)

/* Stock firmware hands the card to the USB host. A missing or
 * unreadable controller state is not evidence of a disconnect. */
static inline enum panel_card card_usb_status(void)
{
    int fd = open(UDC_STATE, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return CARD_BLOCKED;
    char controller[32] = {0};
    ssize_t n = read(fd, controller, sizeof controller - 1);
    close(fd);
    if (n <= 0 || (size_t)n != strlen(controller)) return CARD_BLOCKED;
    return (!strcmp(controller, "not attached\n") || !strcmp(controller, "not attached"))
        ? CARD_READY : CARD_SHARED;
}

static inline bool card_detached(void)
{
    return card_usb_status() == CARD_READY;
}

#endif
#endif
