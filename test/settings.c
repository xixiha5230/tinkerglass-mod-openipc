/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Exercise the actual migration against a private working directory.
 * Only the SDK's schema-backed reader and atomic writer are substituted. */
#define _DARWIN_C_SOURCE
#include "../preload/rx_settings.c"
#include "tune_guard.h"
#include <assert.h>

static const char *const names[] = {"freq_group", "freq_100", "freq_149", "width"};
static char stored[4][32] = {"5745-5885 MHz", "CH100 5500MHz", "CH161 5805MHz", "20 MHz"};
static const char *osd = "1";
static unsigned writes;

static int directory(int kind, const char *mod, char *dest, int n)
{
    assert(!mod && (kind == TG_PATH_KIND_CONFIG || kind == TG_PATH_KIND_DATA));
    return snprintf(dest, n, "%s", kind == TG_PATH_KIND_CONFIG ? "./openipc.conf" : ".");
}

char *tgc_join(char *dst, size_t n, const char *dir, const char *name)
{
    snprintf(dst, n, "%s/%s", dir, name);
    return dst;
}

static int read_settings(const char *mod, int count, const char *const *keys, char *const *values, int n)
{
    if (count == 1) {
        assert(!mod && !strcmp(keys[0], "record_osd"));
        if (!osd) return -1;
        assert(snprintf(values[0], n, "%s", osd) < n);
        return 0;
    }
    assert(!mod && count == 4);
    for (int i = 0; i < count; ++i) {
        assert(!strcmp(keys[i], names[i]));
        assert(snprintf(values[i], n, "%s", stored[i]) < n);
    }
    return 0;
}

int tgc_cfg_set(const char *mod, int count, const char *const *keys, const char *const *values,
                int *reload, char *bad, size_t cap)
{
    assert(!strcmp(mod, "openipc") && count == 3 && !reload && !bad && !cap);
    assert(!strcmp(keys[0], names[0]) && !strcmp(keys[2], names[3]));
    int index = !strcmp(values[0], "5500-5720 MHz") ? 1 : 2;
    assert(!strcmp(keys[1], names[index]));
    strcpy(stored[0], values[0]);
    strcpy(stored[index], values[1]);
    strcpy(stored[3], values[2]);
    ++writes;
    return 0;
}

int main(void)
{
    tg_host h = {.mod_id="openipc", .path=directory, .cfg_get_many=read_settings};
    struct openipc_input input = {0};
    FILE *cfg = fopen("openipc.conf", "w");
    assert(cfg && fputs("source=Local pipe\nband=36-48\nchannel=36\n", cfg) >= 0 && !fclose(cfg));
    openipc_settings_init(&h);
    assert(!writes && openipc_read_input(&input) && input.channel == 161 && input.width == 20);
    bool enabled = false;
    assert(openipc_read_record_osd(&enabled) && enabled);
    osd = "0";
    assert(openipc_read_record_osd(&enabled) && !enabled);
    assert(tune_store(".", 104));
    openipc_settings_init(&h);
    assert(writes == 1 && openipc_read_input(&input) && input.channel == 104 && input.width == 20);
    assert(openipc_save_input((struct openipc_input){157, 40}));
    assert(writes == 2 && openipc_read_input(&input) && input.channel == 157 && input.width == 40);
    assert(openipc_read_record_osd(&enabled) && !enabled);
    osd = NULL;
    assert(!openipc_read_record_osd(&enabled) && !enabled);
    osd = "bad";
    assert(!openipc_read_record_osd(&enabled) && !enabled);
    osd = "1";
    assert(openipc_read_record_osd(&enabled) && enabled);
    /* A reboot must not overwrite the new pair with the old HT20 file. */
    cfg = fopen("openipc.conf", "a");
    assert(cfg && fputs("width=40 MHz\n", cfg) >= 0 && !fclose(cfg));
    openipc_settings_init(&h);
    assert(writes == 2 && openipc_read_input(&input) && input.channel == 157 && input.width == 40);
    assert(!openipc_save_input((struct openipc_input){36, 40}));
    assert(!openipc_save_input((struct openipc_input){161, 80}));
    strcpy(stored[2], "CH157 5805MHz");
    assert(!openipc_read_input(&input));
    assert(!unlink("openipc.conf") && !symlink(OPENIPC_CHANNEL_FILE, "openipc.conf"));
    openipc_settings_init(&h);
    assert(writes == 2);
    /* A draft may span several console keys, including a band change.
     * Only undo it while the saved receiver still matches that draft. */
    struct openipc_input current = {161, 20}, draft = {100, 40}, newer = {104, 20};
    assert(openipc_save_input(draft));
    uint64_t undo = tune_restore(current, draft);
    osd = "0";
    assert(tune_save(undo));
    assert(openipc_read_input(&input) && tune_word(input) == tune_word(current));
    assert(openipc_read_record_osd(&enabled) && !enabled);
    assert(openipc_save_input(newer));
    assert(tune_save(undo));
    assert(openipc_read_input(&input) && tune_word(input) == tune_word(newer));
    assert(tune_save(tune_word(draft)));
    assert(openipc_read_input(&input) && tune_word(input) == tune_word(draft));
    assert(openipc_read_record_osd(&enabled) && !enabled);
    assert(writes == 6);
    return 0;
}
