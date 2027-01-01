/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1
#include "display_guard.h"
#include <assert.h>

#define LCD "VOP 0 - vop_lcdc0:\n"
#define MENU "   plane 5 -  gfx0: order  2, used by pid 880\n"
#define FREE "   plane 4 - video: unused\n"
#define BUSY "   plane 4 - video: order  0, used by pid 884\n"
#define ACQUIRED "   plane 4 - video: no frame, used by pid 1111\n"

static FILE *fixture(const char *s)
{
    FILE *f = tmpfile();
    assert(f && fputs(s, f) >= 0);
    rewind(f);
    return f;
}

static bool allow(const char *text, int original, int renderer)
{
    struct owners p;
    FILE *f = fixture(text);
    bool ok = display_owners(f, &p) && permitted(p, original, renderer);
    fclose(f);
    return ok;
}

int main(void)
{
    int lock = diagnostic_lock();
    assert(lock >= 0 && diagnostic_lock() == -2);
    close(lock);
    lock = diagnostic_lock();
    assert(lock >= 0);
    close(lock);
    assert(allow(LCD FREE MENU, 0, 0));
    assert(allow(LCD FREE MENU, 880, 0));
    assert(!allow(LCD FREE MENU, 890, 0));
    assert(!allow(LCD BUSY MENU, 0, 0));
    assert(!allow(LCD BUSY MENU, 880, 1111));
    assert(!allow(LCD ACQUIRED MENU, 0, 1111));
    assert(allow(LCD ACQUIRED MENU, 880, 1111));
    assert(allow(LCD BUSY MENU, 880, 884));
    assert(!allow(LCD FREE, 0, 0));
    assert(!allow(LCD FREE "plane 5 - gfx0: order 0, used by pid 880\n", 0, 0));
    assert(!allow(LCD "VOP 1 - vop_lcdc1:\n" FREE MENU, 0, 0));
    assert(!allow(LCD "plane 4 - video: offline\n" MENU, 0, 0));
    assert(!allow(LCD BUSY FREE MENU, 0, 0));

    struct scanout counters;
    FILE *f = fixture("plane 4 - video:\n status : user enabled, actually enabled, src: offline\n"
                      " frame : res: 1920x1080, fmt: yuv420sp-8, idx: 0\n"
                      "  frame cnt: 120, in queue: 1\n frame total drop: 7, repeat: 12\n"
                      "plane 5 - gfx0:\n frame cnt: 500\n");
    assert(video_counters(f, &counters) && counters.frames == 120 && counters.drops == 7);
    fclose(f);
    f = fixture("plane 4 - video:\n status : user disabled, actually disabled\n"
                "plane 5 - gfx0:\n status : user enabled, actually enabled\n"
                "frame : res: 1920x1080, fmt: yuv420sp-8\nframe cnt: 300\nframe total drop: 0\n");
    assert(!video_counters(f, &counters));
    fclose(f);
    return 0;
}
