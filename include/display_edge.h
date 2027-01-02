/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef N3_DISPLAY_EDGE_H
#define N3_DISPLAY_EDGE_H
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The internal display uses VOP 0. Its configuration counter advances
 * shortly before the video plane changes. Ignore other interrupt layouts. */
static inline bool display_config_count(FILE *f, uint32_t *count)
{
    char line[192], first[7], second[5], third[7], last[7], extra;
    if (!fgets(line, sizeof line, f) || !strchr(line, '\n') ||
        sscanf(line, "%6s %4s %6s %6s %c", first, second, third, last, &extra) != 4 ||
        strcmp(first, "VSYNC") || strcmp(second, "CFG") ||
        strcmp(third, "BLANK") || strcmp(last, "ERROR") ||
        !fgets(line, sizeof line, f) || strncmp(line, "VOP 0:", 6)) return false;
    const char *p = line + 6;
    uint32_t cfg = 0;
    for (unsigned i = 0; i < 4; ++i) {
        size_t spaces = strspn(p, " \t");
        p += spaces;
        if (!spaces || *p < '0' || *p > '9') return false;
        char *end;
        unsigned long long value = strtoull(p, &end, 10);
        if (value > UINT32_MAX || (i == 3 && value)) return false;
        if (i == 1) cfg = (uint32_t)value;
        p = end;
    }
    if (strcmp(p + strspn(p, " \t"), "\n") || ferror(f)) return false;
    *count = cfg;
    return true;
}

struct display_probe {
    uint64_t next_ms, begin_us;
    uint32_t cfg;
    unsigned left;
};

/* Bound the edge by the start of the previous read and the end of this
 * read. A delayed poll, a missed tick or a reset cannot set the phase. */
static inline uint64_t display_probe_update(struct display_probe *p, uint64_t begin,
                                            uint64_t end, uint32_t count)
{
    if (end < begin || end - begin > 750) {
        p->begin_us = 0;
        return 0;
    }
    uint64_t edge = 0;
    if (p->begin_us && begin > p->begin_us && count - p->cfg == 1 &&
        end - p->begin_us < 2100)
        edge = p->begin_us + (end - p->begin_us) / 2;
    p->begin_us = begin;
    p->cfg = count;
    return edge;
}
#endif
