/* SPDX-License-Identifier: AGPL-3.0-or-later */
#define _DEFAULT_SOURCE
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <string.h>
#include "session.h"
#include "report.h"
#include "channel.h"

int main(void)
{
    assert(channel_supported(48) && !internal_channel(48) && !internal_channel(96));
    assert(internal_channel(100) && internal_channel(144) && internal_channel(149));
    assert(internal_channel(161) && internal_channel(177) && !internal_channel(181));
    assert(!internal_channel(148) && !internal_channel(145) && !internal_channel(163));
    for (unsigned ch = 0; ch < 256; ++ch) {
        int idx = tune_index(ch);
        assert((idx >= 0) == internal_channel(ch));
        if (idx >= 0) {
            assert(tune_channel(idx) == ch);
            assert(tune_center(ch, 20) == 5000 + ch * 5);
            assert(tune_center(ch, 40) == tune_center(tune_channel(idx ^ 1), 40));
            assert(!tune_center(ch, 80));
        } else assert(!tune_center(ch, 20) && !tune_center(ch, 40));
    }
    assert(tune_center(161, 40) == 5795 && !strcmp(tune_mode(161, 40), "HT40-"));
    assert(tune_center(157, 40) == 5795 && !strcmp(tune_mode(157, 40), "HT40+"));
    assert(tune_center(177, 40) == 5875 && tune_center(100, 40) == 5510);
    assert(tune_channel(-1) == 0 && tune_channel(TUNE_COUNT) == 0);
    assert(!tune_saved(".") && !tune_store(".", 36));
    assert(tune_store(".", 157) && tune_saved(".") == 157);
    assert(tune_store(".", 161) && tune_saved(".") == 161);
    assert(!tune_store(".", 147) && tune_saved(".") == 161);
    assert(!rename(OPENIPC_CHANNEL_FILE, "original"));
    assert(!symlink("original", OPENIPC_CHANNEL_FILE));
    assert(!tune_saved(".") && !tune_store(".", 165));
    assert(!unlink(OPENIPC_CHANNEL_FILE) && !rename("original", OPENIPC_CHANNEL_FILE));
    assert(tune_saved(".") == 161);
#if OPENIPC_DEBUG
    for (int i = 0; i < 3; ++i) openipc_summary(AT_FDCWD, "test.report", "%d\n", i);
    for (int i = 0; i < 2; ++i) {
        FILE *f = fopen(i ? "test.report.1" : "test.report", "r");
        assert(f && fgetc(f) == '2' - i && fgetc(f) == '\n' && fgetc(f) == EOF);
        fclose(f);
    }
#endif
    struct viewer_state radio = {.enabled = 1, .menu = 42, .channel = 161, .worker = getpid(),
                                 .requested = 1, .input = INPUT_LISTENING};
    umask(0077);
    assert(radio_released(OPENIPC_RADIO_CTL));
    int lock = radio_claim(&radio);
    assert(!radio_released(OPENIPC_RADIO_CTL));
    assert(lock >= 0 && radio_claim(&radio) < 0 && !radio_bound(&radio));
    radio.input = INPUT_MPDU;
    assert(radio_bound(&radio));
    radio.channel = 165;
    assert(!radio_bound(&radio));
    radio.channel = 161;
    ++radio.requested;
    assert(!radio_bound(&radio));
    --radio.requested;
    ++radio.worker;
    assert(!radio_bound(&radio));
    --radio.worker;
    assert(radio_bound(&radio));
    assert(!session_handoff(&radio, 42, 161, 1));
    radio.enabled = 0;
    assert(!radio_bound(&radio) && session_handoff(&radio, 42, 161, 1));
    assert(!session_handoff(&radio, 24, 161, 1) && !session_handoff(&radio, 42, 165, 1));
    assert(!session_handoff(&radio, 42, 161, 2) && !session_handoff(&radio, 42, 161, 0));
    ++radio.worker;
    assert(!session_handoff(&radio, 42, 161, 1));
    --radio.worker;
    radio.enabled = 1;
    close(lock);
    assert(radio_released(OPENIPC_RADIO_CTL));
    assert(!radio_bound(&radio));
    assert(!session_handoff(&radio, 42, 161, 1));
    assert(!unlink(OPENIPC_RADIO_CTL));
    umask(0077);
    assert(session_key(NULL) < 0 && session_key(".") < 0);
    int key = open("gs.key", O_CREAT | O_EXCL | O_RDWR, 0600);
    assert(key >= 0 && !ftruncate(key, 63) && session_key(".") < 0);
    assert(!ftruncate(key, 64));
    int pinned = session_key(".");
    assert(pinned >= 0 && !fchmod(key, 0644) && session_key(".") < 0);
    assert(!fchmod(key, 0600) && !link("gs.key", "other") && session_key(".") < 0);
    assert(!unlink("gs.key") && !symlink("other", "gs.key") && session_key(".") < 0);
    close(key);
    close(pinned);
    assert(!unlink("gs.key") && !unlink("other"));
    const char *p = OPENIPC_VIEW_CTL;
    uint64_t now = session_ms();
    assert(session_claim(p, 42, 161, now) < 0);
    assert(session_offer(p, 42, 161, now));
    assert(!session_cancel(p, 24, now) && session_cancel(p, 42, now));
    assert(session_claim(p, 42, 161, now) < 0);
    assert(session_offer(p, 42, 161, now));
    assert(session_claim(p, 42, 149, now) < 0 && session_claim(p, 42, 161, now-1) < 0);
    int probe = session_open(p, 0);
    assert(probe >= 0 && session_phase(probe, 42, now) == VIEW_START);
    assert(!session_released(p, 42, now));
    int owner = session_claim(p, 42, 161, now);
    assert(owner >= 0 && !session_offer(p, 42, 149, now));
    const uint32_t listening = INPUT_LISTENING;
    assert(pwrite(owner, &listening, sizeof listening, offsetof(struct viewer_state, input)) == sizeof listening);
    assert(session_phase(probe, 42, now) == VIEW_WAIT);
    assert(session_ready(owner, true) && session_phase(probe, 42, now) == VIEW_PLAY);
    assert(session_ready(owner, false) && session_phase(probe, 42, now) == VIEW_WAIT);
    assert(session_ready(owner, true));
    close(owner);
    assert(session_phase(probe, 42, now) == VIEW_DONE && !session_cancel(p, 42, now));
    assert(session_offer(p, 42, 161, now));
    owner = session_claim(p, 42, 161, now);
    assert(owner >= 0 && session_ready(owner, true));
    assert(!session_cancel(p, 42, 0) && !session_cancel(p, 42, now-1));
    assert(!session_quiesce(p, 42, now, VIEW_PLAY, false));
    assert(session_phase(probe, 42, now) == VIEW_PLAY);
    assert(!session_quiesce(p, 42, now-1, VIEW_PLAY, true));
    assert(session_phase(probe, 42, now) == VIEW_PLAY);
    assert(!session_quiesce(p, 42, now, VIEW_PLAY, true));
    assert(session_ready(owner, true) && session_phase(probe, 42, now) == VIEW_DONE);
    assert(!session_quiesce(p, 42, now, VIEW_DONE, true));
    assert(!session_video_released(p, 42, now));
    const uint32_t drained = INPUT_VIDEO_RELEASED;
    assert(pwrite(owner, &drained, sizeof drained, offsetof(struct viewer_state, input)) == sizeof drained);
    assert(!session_video_released(p, 42, now)); /* ready is still set */
    assert(session_ready(owner, false) && session_video_released(p, 42, now));
    assert(!session_video_released(p, 41, now) && !session_video_released(p, 42, now - 1));
    assert(!session_released(p, 42, now) && !session_offer(p, 42, 161, now));
    close(owner);
    assert(!session_quiesce(p, 42, now, VIEW_DONE, false));
    assert(session_quiesce(p, 42, now, VIEW_DONE, true));
    assert(session_released(p, 42, now));
    assert(!session_released(p, 41, now) && !session_released(p, 42, now-1));
    close(probe);
    assert(!unlink(p) && !symlink("other", p) && !session_offer(p, 42, 161, now));
    return 0;
}
