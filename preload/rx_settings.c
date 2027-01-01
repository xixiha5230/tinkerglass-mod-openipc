/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The goggles' settings page and the DJI Transmission page must observe
 * the same pair. Use core.settings' writer, lock and atomic file replace. */
#define _GNU_SOURCE
#include <string.h>
#include "tg.h"
#include "tgc.h"
#include "aircraft.h"
#include "channel.h"

static const tg_host *settings;
static bool writable;
static const char *const keys[] = {"freq_group", "freq_100", "freq_149", "width"};
static const char *const groups[] = {"5500-5720 MHz", "5745-5885 MHz"};

/* Read independently of the frequency pair. A recording preference
 * must never change a tuning request or prevent live reception. */
bool openipc_read_record_osd(bool *enabled)
{
    const char *key = "record_osd";
    char value[8] = {0}, *out = value;
    if (!settings || settings->cfg_get_many(NULL, 1, &key, &out, sizeof value) < 0 ||
        (strcmp(value, "0") && strcmp(value, "1"))) return false;
    *enabled = value[0] == '1';
    return true;
}

bool openipc_read_input(struct openipc_input *input)
{
    char values[4][32] = {{0}};
    char *out[] = {values[0], values[1], values[2], values[3]};
    if (!settings || settings->cfg_get_many(NULL, 4, keys, out, sizeof values[0]) < 0) return false;
    int group = !strcmp(out[0], groups[0]) ? 0 : !strcmp(out[0], groups[1]) ? 1 : -1;
    unsigned width = !strcmp(out[3], "20 MHz") ? 20 : !strcmp(out[3], "40 MHz") ? 40 : 0;
    if (group < 0 || !width) return false;
    char label[32];
    for (int i = 0; i < TUNE_COUNT; ++i) {
        unsigned ch = tune_channel(i);
        if ((ch >= 149) == group && tune_label(ch, label, sizeof label) &&
            !strcmp(label, out[1 + group])) {
            *input = (struct openipc_input){ch, width};
            return true;
        }
    }
    return false;
}

bool openipc_save_input(struct openipc_input input)
{
    char label[32];
    if (!writable || !tune_width(input.width) || !tune_label(input.channel, label, sizeof label))
        return false;
    int group = input.channel >= 149;
    const char *names[] = {keys[0], keys[1 + group], keys[3]};
    const char *values[] = {groups[group], label, input.width == 40 ? "40 MHz" : "20 MHz"};
    return tgc_cfg_set("openipc", 3, names, values, NULL, NULL, 0) == 0;
}

void openipc_settings_init(const tg_host *h)
{
    settings = h;
    char file[TGC_PATH_MAX], expected[TGC_PATH_MAX], dir[TGC_PATH_MAX];
    tgc_join(expected, sizeof expected, TG_PATH_CONFIG, "openipc.conf");
    writable = h->path && h->path(TG_PATH_KIND_CONFIG, NULL, file, sizeof file) > 0 &&
               !strcmp(file, expected) && h->mod_id && !strcmp(h->mod_id, "openipc");
    if (!writable || h->path(TG_PATH_KIND_DATA, NULL, dir, sizeof dir) <= 0) return;
    /* A pre-0.4.16 diagnostic group is never a radio setting. Import
     * only a confirmed native channel, and only before the first new edit. */
    unsigned old = tune_saved(dir);
    if (!old) return;
    char buf[8193];
    int fd = open(file, O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW | O_RDONLY);
    if (fd >= 0) {
        struct stat st;
        ssize_t n = !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_nlink == 1 &&
                    st.st_size < (off_t)sizeof buf ? read(fd, buf, sizeof buf - 1) : -1;
        close(fd);
        if (n < 0 || n != st.st_size) return;
        buf[n] = 0;
        char *save = NULL;
        for (char *line = strtok_r(buf, "\n", &save); line; line = strtok_r(NULL, "\n", &save))
            if (!strncmp(line, "freq_", 5) || !strncmp(line, "width=", 6)) return;
    } else if (errno != ENOENT) return;
    if (!openipc_save_input((struct openipc_input){old, 20}))
        TG_LOG(h, TG_WARN, "OpenIPC receiver settings migration deferred");
}
