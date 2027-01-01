/* SPDX-License-Identifier: AGPL-3.0-or-later */
#define _DARWIN_C_SOURCE
#define _DEFAULT_SOURCE
#include <assert.h>
#include "tune_guard.h"
#include "tune_writer.h"

static atomic_bool entered, release;
static uint64_t writes[4];
static int count;

static void slow_save(uint64_t request)
{
    assert(count < 4);
    writes[count++] = request;
    atomic_store(&entered, true);
    while (!atomic_load(&release)) usleep(1000);
}

static void delayed_storage(void)
{
    struct tune_writer writer = {.write = slow_save};
    struct openipc_input live = {161, 20}, draft = {157, 40};
    uint64_t rollback = tune_restore(live, draft);
    atomic_store(&writer.next, rollback);
    tune_flush(&writer);
    for (int i = 0; i < 1000 && !atomic_load(&entered); ++i) usleep(1000);
    assert(atomic_load(&entered));
    /* Observation keeps running even if storage is blocked. A later
     * confirmation must be written after the rollback, never before it. */
    atomic_store(&writer.next, tune_word(live));
    atomic_store(&writer.next, tune_word(draft));
    for (int i = 0; i < 20; ++i) {
        tune_flush(&writer);
        assert(tune_writing(&writer) && count == 1);
    }
    atomic_store(&release, true);
    for (int i = 0; i < 1000 && tune_writing(&writer); ++i) usleep(1000);
    assert(!tune_writing(&writer) && count == 2);
    assert(writes[0] == rollback && writes[1] == tune_word(draft));
    atomic_store(&writer.next, tune_word(live));
    tune_flush(&writer);
    tune_finish(&writer);
    assert(!tune_writing(&writer) && count == 3 && writes[2] == tune_word(live));
    atomic_store(&writer.next, rollback);
    tune_finish(&writer);
    assert(count == 4 && writes[3] == rollback);
}

int main(void)
{
    struct openipc_input current = {161, 20};
    assert(!tune_editing("popup.lock"));
    int lock = open("popup.lock", O_CREAT | O_RDWR, 0600);
    assert(lock >= 0 && !flock(lock, LOCK_EX | LOCK_NB));
    assert(tune_editing("popup.lock"));
    for (int i = 0; i < TUNE_COUNT; ++i) {
        for (unsigned mhz = 20; mhz <= 40; mhz += 20) {
            struct openipc_input target = {tune_channel(i), mhz};
            struct openipc_input copy = tune_unpack(tune_word(target));
            assert(copy.channel == target.channel && copy.width == target.width);
            bool same = target.channel == current.channel && mhz == current.width;
            assert(tune_decide(current, target, true, true) == (same ? TUNE_SAME : TUNE_WAIT));
            assert(tune_decide(current, target, true, false) == (same ? TUNE_SAME : TUNE_CONFIRM));
            assert(tune_decide(current, target, false, true) == (same ? TUNE_SAME : TUNE_DIRECT));
            assert(tune_decide(current, target, false, false) == (same ? TUNE_SAME : TUNE_DIRECT));
        }
    }
    assert(!close(lock));
    assert(!tune_editing("popup.lock"));
    assert(!unlink("popup.lock"));
    delayed_storage();
    return 0;
}
