/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include "display_edge.h"

#define HEADER "\t   VSYNC     CFG      BLANK   ERROR\n"

static bool parse(const char *s, uint32_t *count)
{
    FILE *f = tmpfile();
    assert(f && fputs(s, f) >= 0);
    rewind(f);
    bool ok = display_config_count(f, count);
    fclose(f);
    return ok;
}

int main(void)
{
    uint32_t count = 0;
    assert(parse(HEADER "VOP 0:\t  390117   390114   390116        0\n"
                        "VOP 1:\t  0 0 0 0\n", &count));
    assert(count == 390114);
    assert(!parse("VSYNCCFG BLANK ERROR\nVOP 0: 20 19 20 0\n", &count));
    assert(!parse("VSYNC CFG BLANK ERROR IRQ\nVOP 0: 20 19 20 0\n", &count));
    assert(!parse("CFG VSYNC BLANK ERROR\nVOP 0: 20 19 20 0\n", &count));
    assert(!parse(HEADER "VOP 1: 20 19 20 0\n", &count));
    assert(!parse(HEADER "VOP 0: 20 19 20 1\n", &count));
    assert(!parse(HEADER "VOP 0: 20 19 20 0 0\n", &count));
    assert(!parse(HEADER "VOP 0: 20 19 20 0", &count));
    assert(!parse(HEADER "VOP 0: 20 -1 20 0\n", &count));
    assert(!parse(HEADER "VOP 0: 20 4294967296 20 0\n", &count));
    assert(!parse(HEADER "VOP 0: 20 19", &count));
    assert(count == 390114);

    struct display_probe p = {0};
    assert(!display_probe_update(&p, 10000, 10120, 10));
    assert(!display_probe_update(&p, 11100, 11200, 10));
    assert(display_probe_update(&p, 12200, 12400, 11) == 11750);
    assert(!display_probe_update(&p, 13500, 13600, 13)); /* skipped */
    assert(!display_probe_update(&p, 15500, 15600, 14)); /* wide bracket */
    assert(!display_probe_update(&p, 16600, 17351, 15)); /* slow read */
    assert(!display_probe_update(&p, 17500, 17550, 16));
    assert(!display_probe_update(&p, 18000, 17900, 17));
    assert(!display_probe_update(&p, 19000, 19100, UINT32_MAX));
    assert(display_probe_update(&p, 20100, 20200, 0) == 19600);
    assert(!display_probe_update(&p, 20100, 20150, 1));
    return 0;
}
