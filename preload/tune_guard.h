/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef OPENIPC_TUNE_GUARD_H
#define OPENIPC_TUNE_GUARD_H
#include "aircraft.h"
#include "channel.h"

/* The console saves each step of an enum. Once a picture has appeared,
 * keep that input through menu navigation and short signal losses. */
enum tune_action { TUNE_SAME, TUNE_WAIT, TUNE_DIRECT, TUNE_CONFIRM };
static inline unsigned tune_word(struct openipc_input input)
{
    return (input.width << 16) | input.channel;
}

static inline struct openipc_input tune_unpack(unsigned word)
{
    return (struct openipc_input){word & 0xffffu, word >> 16};
}

static inline enum tune_action tune_decide(struct openipc_input current, struct openipc_input target,
                                            bool protected, bool editing)
{
    if (tune_word(current) == tune_word(target)) return TUNE_SAME;
    if (!protected) return TUNE_DIRECT;
    return editing ? TUNE_WAIT : TUNE_CONFIRM;
}

/* core.display keeps every key while a popup owns its exclusive lock.
 * Probe only during an edit, on the observer. Never create or unlink it. */
static inline bool tune_editing(const char *path)
{
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return false;
    bool held = flock(fd, LOCK_SH | LOCK_NB) != 0;
    close(fd);
    return held;
}

/* The upper word, when present, is the draft to undo. A newer edit
 * takes priority. The lower word is the last confirmed receiver input. */
static inline uint64_t tune_restore(struct openipc_input current, struct openipc_input draft)
{
    return ((uint64_t)tune_word(draft) << 32) | tune_word(current);
}

static inline bool tune_save(uint64_t request)
{
    unsigned draft = request >> 32;
    struct openipc_input latest;
    if (draft) {
        if (!openipc_read_input(&latest)) return false;
        if (tune_word(latest) != draft) return true;
    }
    return openipc_save_input(tune_unpack((unsigned)request));
}
#endif
