/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef N3_NATIVE_DISPLAY_GUARD_H
#define N3_NATIVE_DISPLAY_GUARD_H
#include <stdbool.h>
#include <stdio.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#include <string.h>

/* Only VOP0 is the internal screen. An unrecognized layout is not idle. */
struct owners { int video, menu; };

static inline bool display_owners(FILE *f, struct owners *p)
{
    char line[256];
    bool lcd = false;
    *p = (struct owners){-1, -1};
    while (fgets(line, sizeof line, f)) {
        if (strstr(line, "VOP 1 -")) break;
        if (strstr(line, "VOP 0 - vop_lcdc0:")) lcd = true;
        if (!lcd) continue;
        const char *row = line + strspn(line, " \t");
        int pid;
        if (strncmp(row, "plane 4 -", 9) == 0) {
            if (p->video >= 0) return false;
            if (!strcmp(row, "plane 4 - video: unused\n")) p->video = 0;
            else if ((sscanf(row, "plane 4 - video: order 0, used by pid %d", &pid) == 1 ||
                      sscanf(row, "plane 4 - video: no frame, used by pid %d", &pid) == 1)
                      && pid > 1) p->video = pid;
            else return false;
        }
        if (strncmp(row, "plane 5 -", 9) == 0) {
            if (p->menu >= 0 ||
                sscanf(row, "plane 5 - gfx0: order 2, used by pid %d", &pid) != 1 || pid <= 1)
                return false;
            p->menu = pid;
        }
    }
    return !ferror(f) && p->video >= 0 && p->menu > 1;
}

static inline bool permitted(struct owners p, int initial_menu, int allowed_video)
{
    if (p.menu <= 1 || (initial_menu && p.menu != initial_menu)) return false;
    return p.video == 0 || (initial_menu && allowed_video > 1 && p.video == allowed_video);
}

struct scanout { unsigned frames, drops; };

static inline bool video_counters(FILE *f, struct scanout *s)
{
    char line[256];
    bool video = false, enabled = false, nv12 = false, frames = false, drops = false;
    while (fgets(line, sizeof line, f)) {
        if (strstr(line, "plane 4 - video:")) video = true;
        if (!video) continue;
        if (strstr(line, "plane 5 -")) break;
        if (strstr(line, "user enabled, actually enabled")) enabled = true;
        if (strstr(line, "res: 1920x1080, fmt: yuv420sp-8")) nv12 = true;
        if (sscanf(line, " frame cnt: %u", &s->frames) == 1) frames = true;
        if (sscanf(line, " frame total drop: %u", &s->drops) == 1) drops = true;
    }
    return !ferror(f) && enabled && nv12 && frames && drops;
}

/* Only retry a missing row. A changed owner, unexpected order or
 * malformed layout is never a successful read. */
static inline bool read_display_owners(struct owners *p)
{
    *p = (struct owners){-1, -1};
    for (int i = 0; i < 2; ++i) {
        FILE *f = fopen("/proc/display/status", "re");
        if (!f) return false;
        bool ok = display_owners(f, p);
        fclose(f);
        if (ok) return true;
        if (p->menu >= 0 || p->video < 0) return false;
    }
    return false;
}

/* Never block playback on another reader of the display diagnostics.
 * Serialize access using the session's working directory. */
static inline int diagnostic_lock(void)
{
    int fd = open(".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return -1;
    if (!flock(fd, LOCK_EX | LOCK_NB)) return fd;
    int why = errno;
    close(fd);
    return why == EWOULDBLOCK ? -2 : -1;
}
#endif
