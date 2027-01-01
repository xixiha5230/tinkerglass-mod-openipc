/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* A single Tinkerglass selection owns the radio, WFB child and OMX viewer. */
#define _GNU_SOURCE
#include <signal.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <stdatomic.h>
#include <string.h>
#include <poll.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <pthread.h>
#include "session.h"
#include "wfb_meter.h"
#include <inttypes.h>
#include <sys/mman.h>
#include "display_guard.h"
#include "tg_view.h"
#include "report.h"
#include "meter.h"
#include "quality.h"
extern int openipc_internal_receiver(unsigned ui, pid_t viewer, int pipe_out, unsigned width);

extern int openipc_wfb(const char *key, struct n3_wfb_meter *);
static struct n3_wfb_meter *air;
extern int n3_play_stream(int fd, int menu, bool (*notify)(bool));
static int owner_fd = -1;
static int ui;
static uint64_t selection;
static unsigned selected_channel;
void openipc_measure(uint64_t ms, uint64_t bytes, bool clean)
{
    static struct meter_window window;
    static struct meter_sample latest;
    static uint64_t first, last_post;
    bool reset = meter_advance(&latest, selection, ms);
    latest.clean = clean;
    if (reset) window = (struct meter_window){0};
    uint64_t start = window.first;
    uint32_t kbps = meter_count(&window, ms, bytes);
    bool rate_changed = window.first != start;
    if (rate_changed) {
        uint64_t last = air ? __atomic_load_n(&air->snapshot, __ATOMIC_RELAXED) : 0;
        latest.kbps = kbps;
        latest.quality = kbps ? openipc_quality(first, last) : 0;
        first = last;
    }
    if (rate_changed || ms - last_post >= PICTURE_POST_MS) {
        meter_send((unsigned)ui, latest);
        last_post = ms;
    }
}
static pthread_t player;
static atomic_bool finished;
static volatile sig_atomic_t leaving;

static void leave(int sig) { (void)sig; leaving = 1; }
static bool notify(bool live) { return session_ready(owner_fd, live); }
static void input_state(uint32_t state)
{
    (void)pwrite(owner_fd, &state, sizeof state, offsetof(struct viewer_state, input));
}

bool openipc_radio_bound(int menu, bool *handoff)
{
    struct viewer_state s;
    *handoff = false;
    if (leaving || ui != menu || pread(owner_fd, &s, sizeof s, 0) != sizeof s ||
        s.menu != (uint32_t)menu) return false;
    *handoff = session_handoff(&s, (unsigned)menu, selected_channel, selection);
    if (s.requested != selection || s.channel != selected_channel) return false;
    return radio_bound(&s);
}

static bool active(void)
{
    struct viewer_state s;
    return !leaving && pread(owner_fd, &s, sizeof s, 0) == sizeof s &&
           s.menu == (uint32_t)ui && s.worker == (uint32_t)getpid() && s.enabled == 1 &&
           tg_menu_healthy(ui);
}

static void *control(void *arg)
{
    int fd = *(const int *)arg;
    while (!atomic_load(&finished)) {
        if (!active()) {
            if (shutdown(fd, SHUT_RDWR) < 0 && errno == ENOTSOCK)
                pthread_kill(player, SIGTERM);
            break;
        }
        usleep(150000);
    }
    return NULL;
}

static int play(int fd)
{
    pthread_t th;
    player = pthread_self();
    if (!active() || pthread_create(&th, NULL, control, &fd)) return 5;
    int rc = n3_play_stream(fd, ui, notify);
    atomic_store(&finished, true);
    pthread_join(th, NULL);
    return rc;
}

/* Start before the first viewer thread and before OMX. The child's only
 * input is a pipe of MPDUs. Unpaired data can never open the decoder.
 * Only a complete picture can get a VIDEO0 lease. */
static int receive_mpdu(int fd)
{
    int key = session_key(getenv("TG_DATA_DIR")), au[2];
    if (key < 0) return 7;
    if (pipe2(au, O_CLOEXEC)) {
        close(key);
        return 5;
    }
    (void)fcntl(au[1], F_SETPIPE_SZ, 256 * 1024);
    air = mmap(NULL, sizeof *air, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (air == MAP_FAILED) air = NULL;  /* Telemetry is optional. */
    pid_t parent = getpid();
    pid_t child = fork();
    if (!child) {
        (void)prctl(PR_SET_NAME, "openipc-wfb", 0, 0, 0);
        close(owner_fd);
        close(au[0]);
        signal(SIGTERM, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        signal(SIGPIPE, SIG_DFL);
        if (prctl(PR_SET_PDEATHSIG, SIGTERM, 0, 0, 0) || getppid() != parent) _exit(5);
        int flags = fcntl(fd, F_GETFL);
        if (flags < 0 || fcntl(fd, F_SETFL, flags & ~O_NONBLOCK) ||
            dup2(fd, STDIN_FILENO) < 0 || dup2(au[1], STDOUT_FILENO) < 0) _exit(5);
        close(fd);
        close(au[1]);
        /* Pin the verified inode through wfb-ng's standard key-file API. */
        char path[48];
        snprintf(path, sizeof path, "/proc/self/fd/%d", key);
        _exit(openipc_wfb(path, air));
    }
    close(key);
    close(au[1]);
    int rc = 5;
    if (child > 0) {
        /* No wall-clock timeout for the first authenticated IRAP. The
         * viewer's independent cancellation path also covers a silent RF. */
        struct pollfd input = {au[0], POLLIN, 0};
        while (active()) {
            int n = poll(&input, 1, 150);
            if (!n || (n < 0 && errno == EINTR)) continue;
            if (n > 0 && (input.revents & POLLIN)) rc = play(au[0]);
            break;
        }
        kill(child, SIGTERM);
        /* Reap a paused WFB worker as well as a running one. */
        kill(child, SIGCONT);
        while (waitpid(child, NULL, 0) < 0 && errno == EINTR) {}
    }
    if (air) {
#if OPENIPC_DEBUG
        if (child > 0)
            openipc_summary(AT_FDCWD, "wfb.report",
                "viewer=%d fragments=%" PRIu64 " missing=%" PRIu64 " repaired=%" PRIu64
                " unrepaired=%" PRIu64 " rtp=%" PRIu64 " lost=%" PRIu64 " gaps=%" PRIu64
                " assembly_p50_us=%" PRIu64 " assembly_p95_us=%" PRIu64 "\n",
                getpid(), air->fragments, air->missing, air->repaired, air->unrepaired,
                air->rtp, air->lost, air->gaps,
                timing_percentile(&air->assembly, 50), timing_percentile(&air->assembly, 95));
#endif
        munmap(air, sizeof *air);
        air = NULL;
    }
    close(au[0]);
    return rc;
}

/* Keep the supervisor independent of WFB, OMX and the UI. The anonymous
 * pipe is private to one selection. Its only writer is the USB worker.
 * Receiver restoration must finish before the selection lock is released. */
static int onboard(unsigned width)
{
    int mpdu[2];
    if (pipe2(mpdu, O_CLOEXEC | O_NONBLOCK)) return 5;
    (void)fcntl(mpdu[1], F_SETPIPE_SZ, 512 * 1024);
#if OPENIPC_DEBUG
    int capacity = fcntl(mpdu[1], F_GETPIPE_SZ);
#endif
    input_state(INPUT_LISTENING);
    pid_t viewer = getpid(), supervisor = fork();
    if (!supervisor) {
        (void)prctl(PR_SET_NAME, "openipc-watch", 0, 0, 0);
        close(owner_fd);
        close(mpdu[0]);
        _exit(openipc_internal_receiver((unsigned)ui, viewer, mpdu[1], width));
    }
    close(mpdu[1]);
    int rc = 5, status = 0, radio = -1;
    if (supervisor > 0) {
        struct pollfd input = {mpdu[0], POLLIN, 0};
        while (active()) {
            int n = poll(&input, 1, 150);
            if (!n || (n < 0 && errno == EINTR)) continue;
            if (n > 0 && (input.revents & POLLIN)) {
                input_state(INPUT_MPDU);
                rc = receive_mpdu(input.fd);
            }
            break;
        }
        /* All native video calls and the WFB worker have finished. The
         * video watchdog must not kill a healthy receiver restoration, which
         * can take longer than the decoder shutdown budget. */
        alarm(0);
        session_ready(owner_fd, false);
        input_state(INPUT_VIDEO_RELEASED);
        if (active()) kill(supervisor, SIGTERM);
        pid_t done;
        do done = waitpid(supervisor, &status, 0); while (done < 0 && errno == EINTR);
        if (done == supervisor && WIFEXITED(status)) radio = WEXITSTATUS(status);
        if (radio != 0) rc = 8;
    }
    close(mpdu[0]);
#if OPENIPC_DEBUG
    openipc_summary(AT_FDCWD, "session.report", "viewer=%d rc=%d radio=%d pipe=%d\n",
                    viewer, rc, radio, capacity);
#endif
    return rc;
}

static uint64_t number(const char *s)
{
    char *end;
    if (!s || *s < '0' || *s > '9') return 0;
    errno = 0;
    unsigned long long n = strtoull(s, &end, 10);
    return *end || errno ? 0 : n;
}

int main(int argc, char **argv)
{
    const char *id = getenv("TG_MOD_ID"), *dir = getenv("TG_RUN_DIR");
    const char *by = getenv("TG_LAUNCHED_BY");
    if (argc != 5 || !id || strcmp(id, "openipc") || !dir || !*dir ||
        !by || strcmp(by, "request")) return 64;
    bool wide = !strcmp(argv[4], "--internal40");
    if (!wide && strcmp(argv[4], "--internal")) return 64;
    uint64_t menu = number(argv[1]), ch = number(argv[2]), start = number(argv[3]);
    if (menu < 2 || menu > INT32_MAX || ch > 177 || !internal_channel((unsigned)ch) ||
        !start || session_ms() - start > LAUNCH_WINDOW_MS) return 64;
    struct owners p;
    ui = (int)menu;
    if (!tg_menu_healthy(ui) || !read_display_owners(&p) || p.video || p.menu != ui ||
        chdir(dir) < 0) return 2;
    signal(SIGTERM, leave);
    signal(SIGINT, leave);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGCHLD, SIG_DFL);
    umask(0077);
    owner_fd = session_claim(OPENIPC_VIEW_CTL, ui, (unsigned)ch, start);
    if (owner_fd < 0) return 3;
    selection = start;
    selected_channel = (unsigned)ch;
    int rc = onboard(wide ? 40 : 20);
    input_state(INPUT_COMPLETE + rc);
    session_stop(owner_fd);
    close(owner_fd);
    return rc;
}
