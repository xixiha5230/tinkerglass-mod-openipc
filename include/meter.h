/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef OPENIPC_METER_H
#define OPENIPC_METER_H
#include <stdint.h>
#include <stdbool.h>

enum { METER_INTERVAL_MS = 1000, METER_VALID_MS = 1600, METER_MAX_KBPS = 200000,
       PICTURE_GAP_MS = 400, PICTURE_POST_MS = 75, OBSERVER_MS = 200 };
/* The renderer normally samples every 100–120 ms. Forward each such
 * observation so a periodic stock check between observer ticks cannot
 * mistake a healthy picture for a signal gap. */
_Static_assert(OBSERVER_MS + 120 < PICTURE_GAP_MS, "reserve time for recorder scheduling");
struct meter_window { uint64_t first, bytes, last; };
struct meter_sample { uint64_t token, at; uint32_t kbps; uint16_t quality, clean; uint64_t since; };
_Static_assert(sizeof(struct meter_sample) == 32, "local VIDEO0 evidence ABI");

/* A new sample is created only on advancement of the viewer-owned
 * scanout. Preserve the start time of this unbroken run, even if the UI
 * misses a short gap and reads only the first picture after recovery. */
static inline bool meter_advance(struct meter_sample *s, uint64_t token, uint64_t now)
{
    bool reset = !s->since || token != s->token || now - s->at >= PICTURE_GAP_MS;
    if (reset) *s = (struct meter_sample){.token=token, .since=now};
    s->at = now;
    return reset;
}

static inline bool picture_recent(uint64_t at, uint64_t now)
{
    return at && now >= at && now - at < PICTURE_GAP_MS;
}

static inline bool meter_valid(struct meter_sample s, uint64_t token, uint64_t now)
{
    return token && s.token == token && s.since >= token && s.at >= s.since &&
           now >= s.at && now - s.at <= METER_VALID_MS && s.quality <= 100 && s.clean <= 1 &&
           s.kbps <= METER_MAX_KBPS;
}

struct picture_run { uint64_t token, since; };
static inline bool picture_progress(struct picture_run *run, struct meter_sample s, uint64_t token,
                                    uint64_t now)
{
    if (!meter_valid(s, token, now) || !picture_recent(s.at, now)) {
        *run = (struct picture_run){0};
        return false;
    }
    bool crossed_gap = run->since && (run->token != token || run->since != s.since);
    *run = (struct picture_run){token, s.since};
    return !crossed_gap && s.at > s.since;
}

/* Measure compressed video accepted by the hardware decoder. Exclude
 * WFB headers, parity, retransmissions and trimmed AUs. A pause starts
 * a fresh window. The clock and totals do not wrap at 4 GiB or 49 days. */
static inline uint32_t meter_count(struct meter_window *w, uint64_t now, uint64_t total)
{
    if (!w->first || now - w->last > 500 || total < w->bytes) {
        *w = (struct meter_window){now, total, now};
        return 0;
    }
    w->last = now;
    uint64_t elapsed = now - w->first;
    if (elapsed < METER_INTERVAL_MS) return 0;
    uint64_t bytes = total - w->bytes;
    *w = (struct meter_window){now, total, now};
    if (bytes > elapsed * METER_MAX_KBPS / 8) return 0;
    return (uint32_t)((bytes * 8 + elapsed / 2) / elapsed);
}

static inline uint32_t meter_value(struct meter_sample s, uint64_t token, uint64_t now)
{
    return meter_valid(s, token, now) ? s.kbps : 0;
}

#ifdef __linux__
#include "session.h"
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>

/* Lightweight VIDEO0 pulses carry the most recent one-second bitrate.
 * No file writes or image data. There is no command channel. The kernel
 * provides sender process metadata. Match the exact viewer associated with
 * the active selection. Measurement failures never block playback. */
static inline socklen_t meter_address(struct sockaddr_un *to, unsigned ui)
{
    memset(to, 0, sizeof *to);
    to->sun_family = AF_UNIX;
    int n = snprintf(to->sun_path + 1, sizeof to->sun_path - 1, "tg.openipc.video.%u", ui);
    return (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + n);
}

static inline int meter_listen(void)
{
    struct sockaddr_un addr;
    socklen_t size = meter_address(&addr, (unsigned)getpid());
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0), one = 1;
    if (fd < 0) return -1;
    if (!setsockopt(fd, SOL_SOCKET, SO_PASSCRED, &one, sizeof one) &&
        !bind(fd, (struct sockaddr *)&addr, size)) return fd;
    close(fd);
    return -1;
}

static inline void meter_send(unsigned ui, struct meter_sample sample)
{
    struct sockaddr_un addr;
    socklen_t size = meter_address(&addr, ui);
    /* Only the viewer's render thread sends. One descriptor per viewer,
     * released on process exit. No reconnect loop or blocking sends. */
    static int fd = -1;
    if (fd < 0) fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd >= 0) (void)sendto(fd, &sample, sizeof sample, MSG_NOSIGNAL, (struct sockaddr *)&addr, size);
}

static inline void meter_read(int fd, int session, uint64_t token, struct meter_sample *latest)
{
    if (fd < 0 || session < 0) return;
    for (unsigned i = 0; i < 4; ++i) {
        struct meter_sample s = {0};
        struct iovec io = {&s, sizeof s};
        union { struct cmsghdr align; unsigned char buf[CMSG_SPACE(sizeof(struct ucred))]; } control;
        struct msghdr msg = {.msg_iov=&io, .msg_iovlen=1, .msg_control=control.buf,
                             .msg_controllen=sizeof control.buf};
        ssize_t n = recvmsg(fd, &msg, MSG_DONTWAIT);
        if (n < 0) return;
        if (n != sizeof s || (msg.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) ||
            !meter_valid(s, token, session_ms()) || (token == latest->token && s.at <= latest->at)) continue;
        struct cmsghdr *c = CMSG_FIRSTHDR(&msg);
        if (!c || c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_CREDENTIALS ||
            c->cmsg_len != CMSG_LEN(sizeof(struct ucred))) continue;
        struct ucred peer;
        memcpy(&peer, CMSG_DATA(c), sizeof peer);
        struct viewer_state v;
        if (peer.uid != geteuid() || peer.pid <= 1 ||
            pread(session, &v, sizeof v, 0) != sizeof v || v.menu != (unsigned)getpid() ||
            v.worker != (unsigned)peer.pid || !v.enabled || !v.ready || v.requested != token) continue;
        *latest = s;
    }
}
#endif
#endif
