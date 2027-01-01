/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef OPENIPC_SESSION_H
#define OPENIPC_SESSION_H
#include <stdbool.h>
#include <stdint.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <errno.h>
#include <stddef.h>
#include <stdio.h>

#define OPENIPC_VIEW_CTL "viewer.state"
enum { LAUNCH_WINDOW_MS = 3000 };
/* One status word per selection. No video or per-frame logs on flash. */
enum viewer_input {
    INPUT_NONE = 0, INPUT_LISTENING = 1, INPUT_MPDU = 5, INPUT_RADIO = 6,
    INPUT_VIDEO_RELEASED = 7, INPUT_COMPLETE = 100
};
struct viewer_state {
    uint32_t enabled, menu, channel, worker;
    uint64_t requested;
    uint32_t ready, input;
};
_Static_assert(sizeof(struct viewer_state) == 32, "viewer.state ABI");
static inline uint64_t session_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
static inline bool channel_supported(unsigned ch)
{
    return (((ch >= 36 && ch <= 48) || (ch >= 100 && ch <= 144)) && ch % 4 == 0) ||
           (ch >= 149 && ch <= 177 && (ch - 149) % 4 == 0);
}

static inline bool internal_channel(unsigned ch)
{
    /* N3 Band 4 synthesizer starts at 5470 MHz. */
    return ch >= 100 && channel_supported(ch);
}

/* User-provided WFB pairing file (gs.key). Never read a link, a shared
 * file, an arbitrary path from a stream, or a file from the package. */
static inline int session_key(const char *dir)
{
    if (!dir || !*dir) return -1;
    int base = open(dir, O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW);
    if (base < 0) return -1;
    int fd = openat(base, "gs.key", O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    close(base);
    if (fd < 0) return -1;
    struct stat s;
    if (!fstat(fd, &s) && S_ISREG(s.st_mode) && s.st_nlink == 1 &&
        s.st_uid == geteuid() && (s.st_mode & 0777) == 0600 && s.st_size == 64) return fd;
    close(fd);
    return -1;
}

static inline int session_open(const char *path, int options)
{
    int fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW | options, 0600);
    struct stat st;
    if (fd < 0) return -1;
    if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_nlink == 1) return fd;
    close(fd);
    return -1;
}

/* A deliberate transition of the internal receiver. The supervisor holds
 * this lock across the receiver worker lifetime and the return to DJI. A
 * stale file, the wrong channel or a previous viewer is never sufficient. */
#define OPENIPC_RADIO_CTL "rf.lock"
static inline bool radio_file(int fd)
{
    struct stat st;
    return fd >= 0 && !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_nlink == 1 &&
           st.st_uid == geteuid() && (st.st_mode & 0777) == 0600;
}

/* The receiver supervisor outlives an abnormal renderer exit. Its own
 * lease remains authoritative until the stock receiver path is restored. */
static inline bool radio_released(const char *path)
{
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return errno == ENOENT;
    bool free = radio_file(fd) && !flock(fd, LOCK_SH | LOCK_NB);
    close(fd);
    return free;
}

static inline int radio_claim(const struct viewer_state *s)
{
    if (!s || !s->enabled || s->input != INPUT_LISTENING || !s->worker || !s->requested) return -1;
    int fd = session_open(OPENIPC_RADIO_CTL, O_CREAT);
    if (fd < 0) return -1;
    if (radio_file(fd) && !flock(fd, LOCK_EX | LOCK_NB) &&
        pwrite(fd, s, sizeof *s, 0) == sizeof *s && !ftruncate(fd, sizeof *s)) return fd;
    close(fd);
    return -1;
}

static inline bool radio_bound(const struct viewer_state *s)
{
    if (!s || s->enabled != 1 || s->input != INPUT_MPDU || !s->requested ||
        s->worker != (uint32_t)getpid()) return false;
    int fd = open(OPENIPC_RADIO_CTL, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return false;
    struct viewer_state owner;
    bool bound = radio_file(fd) && pread(fd, &owner, sizeof owner, 0) == sizeof owner &&
                 owner.menu == s->menu && owner.worker == s->worker && owner.channel == s->channel &&
                 owner.requested == s->requested && owner.enabled == 1 && owner.input == INPUT_LISTENING &&
                 flock(fd, LOCK_SH | LOCK_NB) < 0 && errno == EWOULDBLOCK;
    close(fd);
    return bound;
}

/* The renderer can see the UI's stop word before the control thread
 * delivers its signal. Never infer a stop from a missing RF lease. */
static inline bool session_handoff(const struct viewer_state *s, unsigned menu,
                                   unsigned channel, uint64_t token)
{
    return s && !s->enabled && s->input == INPUT_MPDU && s->worker == (uint32_t)getpid() &&
           s->menu == menu && s->channel == channel && token && s->requested == token;
}

/* Publish before queuing the launch. A selection of DJI between the
 * queue write and the app starting must also cancel this request. */
static inline bool session_offer(const char *path, int menu, unsigned ch, uint64_t now)
{
    int fd = session_open(path, O_CREAT);
    if (fd < 0) return false;
    struct viewer_state s = {.enabled=1, .menu=(uint32_t)menu, .channel=ch, .requested=now};
    bool ok = !flock(fd, LOCK_EX | LOCK_NB) && pwrite(fd, &s, sizeof s, 0) == sizeof s;
    close(fd);
    return ok;
}

/* The caller retains the exclusive lock for the worker's entire lifetime.
 * Only worker is updated so a concurrent stop cannot be undone. */
static inline int session_claim(const char *path, int menu, unsigned ch, uint64_t requested)
{
    int fd = session_open(path, 0);
    if (fd < 0) return -1;
    struct viewer_state s;
    uint32_t worker = (uint32_t)getpid();
    if (!flock(fd, LOCK_EX | LOCK_NB) && pread(fd, &s, sizeof s, 0) == sizeof s &&
        s.enabled == 1 && !s.worker && s.menu == (uint32_t)menu && s.channel == ch &&
        s.requested == requested && session_ms() - requested <= LAUNCH_WINDOW_MS &&
        pwrite(fd, &worker, sizeof worker, offsetof(struct viewer_state, worker)) == sizeof worker)
        return fd;
    close(fd);
    return -1;
}

static inline bool session_stop(int fd)
{
    uint32_t stop = 0;
    return pwrite(fd, &stop, sizeof stop, 0) == sizeof stop;
}

/* A cleared enable bit is only a request. Wait for the old viewer to
 * close its exclusive lease before allowing the stock player to start. */
static inline bool session_released(const char *path, int menu, uint64_t token)
{
    int fd = session_open(path, 0);
    if (fd < 0) return false;
    struct viewer_state s;
    bool done = !flock(fd, LOCK_SH | LOCK_NB) && pread(fd, &s, sizeof s, 0) == sizeof s &&
                s.menu == (uint32_t)menu && token && s.requested == token &&
                (!s.enabled || (s.worker || session_ms() - token > LAUNCH_WINDOW_MS));
    close(fd);
    return done;
}

/* Only a cancelled viewer can release VIDEO0 early. Its independent
 * receiver supervisor can still be waiting for USB enumeration. No other
 * viewer may launch until both leases have been returned. */
static inline bool session_video_released(const char *path, int menu, uint64_t token)
{
    int fd = session_open(path, 0);
    if (fd < 0) return false;
    struct viewer_state s;
    bool done = pread(fd, &s, sizeof s, 0) == sizeof s &&
                s.menu == (uint32_t)menu && token && s.requested == token &&
                !s.enabled && !s.ready && s.worker && s.input == INPUT_VIDEO_RELEASED;
    close(fd);
    return done;
}

static inline bool session_cancel(const char *path, int menu, uint64_t token)
{
    int fd = session_open(path, 0);
    if (fd < 0) return false;
    struct viewer_state s;
    bool idle = !flock(fd, LOCK_EX | LOCK_NB);
    bool ok = (idle || errno == EWOULDBLOCK) &&
              pread(fd, &s, sizeof s, 0) == sizeof s && s.menu == (uint32_t)menu &&
              token && s.requested == token && s.enabled == 1 && (!idle || (!s.worker &&
              session_ms() - s.requested <= LAUNCH_WINDOW_MS)) && session_stop(fd);
    close(fd);
    return ok;
}

static inline bool session_ready(int fd, bool ready)
{
    uint32_t value = ready;
    return pwrite(fd, &value, sizeof value, offsetof(struct viewer_state, ready)) == sizeof value;
}

enum viewer_phase { VIEW_DONE, VIEW_START, VIEW_WAIT, VIEW_PLAY };

/* The panel recorder consumes the screen. On a deliberate return or
 * replay request keep VIDEO0 alive during STOPPING, then wait for the
 * lease itself. Never let a delayed cancel stop a newer viewer. */
static inline bool session_quiesce(const char *path, int menu, uint64_t token,
                                   enum viewer_phase phase, bool recorder_idle)
{
    if (!recorder_idle) return false;
    if (phase == VIEW_DONE) return session_released(path, menu, token);
    session_cancel(path, menu, token);
    return false;
}

/* A stale record left after a crash never holds the stock UI awake. */
static inline enum viewer_phase session_phase(int fd, int menu, uint64_t token)
{
    struct viewer_state s;
    if (fd < 0 || pread(fd, &s, sizeof s, 0) != sizeof s ||
        s.menu != (uint32_t)menu || s.requested != token || s.enabled != 1) return VIEW_DONE;
    if (!s.worker) return session_ms() - token <= LAUNCH_WINDOW_MS ? VIEW_START : VIEW_DONE;
    if (!flock(fd, LOCK_SH | LOCK_NB)) {
        flock(fd, LOCK_UN);
        return VIEW_DONE;
    }
    if (errno != EWOULDBLOCK) return VIEW_DONE;
    if (s.ready == 1) return VIEW_PLAY;
    return s.input == INPUT_NONE ? VIEW_START : VIEW_WAIT;
}
#endif
